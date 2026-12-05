// access_core.cpp
#include "access_core.h"

#include <cctype>
#include <sstream>
#include <utility>

namespace kk {

namespace {

std::string trim(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

// Разбор строки CSV с разделителем ';' и полями в кавычках ("" внутри = ").
std::vector<std::string> splitCsvLine(const std::string& line, char delim = ';') {
    std::vector<std::string> out;
    std::string cur;
    bool inQuotes = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inQuotes) {
            if (c == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    cur += '"';
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                cur += c;
            }
        } else if (c == '"') {
            inQuotes = true;
        } else if (c == delim) {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    out.push_back(trim(cur));
    return out;
}

struct Row {
    int line = 0;
    std::vector<std::string> fields;
};

// Читает «полезные» строки: пропускает пустые, комментарии (#) и строку-заголовок.
std::vector<Row> readRows(std::istream& in, const char* headerKey) {
    std::vector<Row> rows;
    std::string line;
    int lineNo = 0;
    bool first = true;
    while (std::getline(in, line)) {
        ++lineNo;
        if (first) {
            first = false;
            // Excel при сохранении «CSV UTF-8» добавляет в начало метку BOM.
            if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        Row r;
        r.line = lineNo;
        r.fields = splitCsvLine(line);
        if (rows.empty() && lowerAscii(r.fields[0]) == headerKey) continue;
        rows.push_back(std::move(r));
    }
    return rows;
}

bool parseInt(const std::string& s, int& v) {
    if (s.empty() || s.size() > 4) return false;
    int r = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
        r = r * 10 + (c - '0');
    }
    v = r;
    return true;
}

// «ЧЧ:ММ» -> минуты от полуночи. Допускается 24:00 как конец суток.
bool parseClock(const std::string& s, int& minutes) {
    const std::size_t colon = s.find(':');
    if (colon == std::string::npos) return false;
    int h = 0, m = 0;
    if (!parseInt(trim(s.substr(0, colon)), h)) return false;
    if (!parseInt(trim(s.substr(colon + 1)), m)) return false;
    if (h < 0 || h > 24 || m < 0 || m > 59) return false;
    if (h == 24 && m != 0) return false;
    minutes = h * 60 + m;
    return true;
}

// Дни недели: "*" или пусто = все; "1-5"; "1,3,5"; "1-3,6"; "6-2" (через воскресенье).
bool parseDays(const std::string& spec, unsigned& mask) {
    const std::string s = trim(spec);
    if (s.empty() || s == "*") {
        mask = 0x7F;
        return true;
    }
    unsigned m = 0;
    std::stringstream ss(s);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        tok = trim(tok);
        int a = 0, b = 0;
        const std::size_t dash = tok.find('-');
        if (dash == std::string::npos) {
            if (!parseInt(tok, a)) return false;
            b = a;
        } else {
            if (!parseInt(trim(tok.substr(0, dash)), a)) return false;
            if (!parseInt(trim(tok.substr(dash + 1)), b)) return false;
        }
        if (a < 1 || a > 7 || b < 1 || b > 7) return false;
        int d = a;
        while (true) {
            m |= 1u << (d - 1);
            if (d == b) break;
            d = d % 7 + 1;
        }
    }
    if (m == 0) return false;
    mask = m;
    return true;
}

bool parseBool(const std::string& s, bool& v) {
    static const char* const yes[] = {"1", "true", "yes", "y", "да", "Да", "ДА"};
    static const char* const no[] = {"0", "false", "no", "n", "нет", "Нет", "НЕТ"};
    const std::string l = lowerAscii(s);
    for (const char* p : yes) {
        if (s == p || l == p) {
            v = true;
            return true;
        }
    }
    for (const char* p : no) {
        if (s == p || l == p) {
            v = false;
            return true;
        }
    }
    return false;
}

std::string warn(const std::string& label, int line, const std::string& msg) {
    return label + ", строка " + std::to_string(line) + ": " + msg;
}

bool dayAllowed(unsigned mask, int weekday) { return (mask >> (weekday - 1)) & 1u; }

bool withinSchedule(const Schedule& s, const TimePoint& t) {
    const int prevDay = (t.weekday == 1) ? 7 : t.weekday - 1;
    if (s.fromMin == s.toMin) {  // одинаковые границы = круглосуточно
        return dayAllowed(s.daysMask, t.weekday);
    }
    if (s.fromMin < s.toMin) {  // обычный интервал в пределах суток
        return dayAllowed(s.daysMask, t.weekday) && t.minutes >= s.fromMin && t.minutes < s.toMin;
    }
    // Интервал через полночь (например, 22:00-06:00).
    // День недели относится к дню, в который интервал начался.
    if (t.minutes >= s.fromMin) return dayAllowed(s.daysMask, t.weekday);
    if (t.minutes < s.toMin) return dayAllowed(s.daysMask, prevDay);
    return false;
}

}  // namespace

std::string AccessCore::normalizeUid(const std::string& raw) {
    std::string out;
    for (const char c : raw) {
        if (c == ' ' || c == ':' || c == '-' || c == '\t' || c == '\r' || c == '\n') continue;
        out += (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
    }
    return out;
}

const char* AccessCore::reasonText(Result r) {
    switch (r) {
        case Result::Granted: return "доступ разрешен";
        case Result::UnknownCard: return "пропуск не найден в базе";
        case Result::NotAllowed: return "для этого пропуска доступ запрещен";
        case Result::ScheduleMissing: return "для пропуска не найдено расписание (см. work_hours.csv)";
        case Result::OutsideHours: return "вне рабочего времени";
    }
    return "";
}

LoadReport AccessCore::loadAccessDb(std::istream& in, const std::string& label) {
    LoadReport rep;
    passes_.clear();
    for (const Row& r : readRows(in, "uid")) {
        if (r.fields.size() < 3) {
            rep.warnings.push_back(warn(label, r.line, "ожидается 3 столбца: uid;allowed;schedule, строка пропущена"));
            continue;
        }
        const std::string uid = normalizeUid(r.fields[0]);
        if (uid.empty()) {
            rep.warnings.push_back(warn(label, r.line, "пустой номер пропуска, строка пропущена"));
            continue;
        }
        PassRecord rec;
        if (!parseBool(r.fields[1], rec.allowed)) {
            rep.warnings.push_back(warn(label, r.line, "непонятное значение разрешения '" + r.fields[1] + "', доступ запрещен"));
            rec.allowed = false;
        }
        rec.schedule = r.fields[2];
        if (passes_.count(uid)) {
            rep.warnings.push_back(warn(label, r.line, "номер " + uid + " повторяется, действует последняя запись"));
        }
        passes_[uid] = rec;
    }
    rep.records = passes_.size();
    return rep;
}

LoadReport AccessCore::loadUsers(std::istream& in, const std::string& label) {
    LoadReport rep;
    users_.clear();
    for (const Row& r : readRows(in, "uid")) {
        if (r.fields.size() < 2) {
            rep.warnings.push_back(warn(label, r.line, "ожидается минимум uid;username, строка пропущена"));
            continue;
        }
        const std::string uid = normalizeUid(r.fields[0]);
        if (uid.empty()) {
            rep.warnings.push_back(warn(label, r.line, "пустой номер пропуска, строка пропущена"));
            continue;
        }
        UserInfo u;
        u.name = r.fields[1];
        u.position = r.fields.size() > 3 ? r.fields[3] : "";
        users_[uid] = u;
    }
    rep.records = users_.size();
    return rep;
}

LoadReport AccessCore::loadSchedules(std::istream& in, const std::string& label) {
    LoadReport rep;
    schedules_.clear();
    for (const Row& r : readRows(in, "schedule")) {
        if (r.fields.size() < 3 || r.fields[0].empty()) {
            rep.warnings.push_back(warn(label, r.line, "ожидается schedule;from;to;days, строка пропущена"));
            continue;
        }
        Schedule s;
        if (!parseClock(r.fields[1], s.fromMin) || !parseClock(r.fields[2], s.toMin)) {
            rep.warnings.push_back(warn(label, r.line, "время должно быть в формате ЧЧ:ММ, строка пропущена"));
            continue;
        }
        const std::string daysSpec = r.fields.size() > 3 ? r.fields[3] : "*";
        if (!parseDays(daysSpec, s.daysMask)) {
            rep.warnings.push_back(warn(label, r.line, "неверно заданы дни недели '" + daysSpec + "', строка пропущена"));
            continue;
        }
        if (schedules_.count(r.fields[0])) {
            rep.warnings.push_back(warn(label, r.line, "расписание '" + r.fields[0] + "' повторяется, действует последнее"));
        }
        schedules_[r.fields[0]] = s;
    }
    rep.records = schedules_.size();
    return rep;
}

Decision AccessCore::check(const std::string& rawUid, const TimePoint& now) const {
    Decision d;
    d.uid = normalizeUid(rawUid);

    const auto u = users_.find(d.uid);
    if (u != users_.end()) {
        d.name = u->second.name;
        d.position = u->second.position;
    }

    const auto p = passes_.find(d.uid);
    if (p == passes_.end()) {
        d.result = Result::UnknownCard;
        return d;
    }
    if (!p->second.allowed) {
        d.result = Result::NotAllowed;
        return d;
    }
    const auto s = schedules_.find(p->second.schedule);
    if (s == schedules_.end()) {
        d.result = Result::ScheduleMissing;  // при любой неясности доступ закрыт
        return d;
    }
    d.result = withinSchedule(s->second, now) ? Result::Granted : Result::OutsideHours;
    return d;
}

}  // namespace kk
