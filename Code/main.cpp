// main.cpp — версия считывателя для ПК.
// Номер пропуска вводится с клавиатуры (позже его даст RFID-модуль на ESP32).
// Сборка:  g++ -std=c++17 -O2 -Wall -Wextra -o reader main.cpp access_core.cpp
//
// Запуск:  ./reader [--data-dir data] [--time "2026-12-01 10:30"]
//   --data-dir  папка с файлами базы (по умолчанию data)
//   --time      зафиксировать «текущее» время для проверки (удобно для тестов)

#include "access_core.h"

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

const char* const kAccessFile = "access_db.csv";
const char* const kUsersFile = "users.csv";
const char* const kHoursFile = "work_hours.csv";
const char* const kLogFile = "данные_о_входе.txt";

// Путь из строки в UTF-8 (чтобы кириллица в именах папок и файлов работала и на Windows).
// В C++20 и новее функция u8path объявлена устаревшей, поэтому там используется u8string.
fs::path makePath(const std::string& utf8) {
#ifdef __cpp_char8_t
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
#else
    return fs::u8path(utf8);
#endif
}

std::string trim(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

// ---------- время ----------

std::optional<std::tm> parseFixedTime(const std::string& s) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    if (std::sscanf(s.c_str(), "%d-%d-%d %d:%d", &y, &mo, &d, &h, &mi) != 5) return std::nullopt;
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_isdst = -1;
    if (std::mktime(&tm) == static_cast<std::time_t>(-1)) return std::nullopt;  // заполняет tm_wday
    return tm;
}

std::tm currentTm(const std::optional<std::tm>& fixed) {
    if (fixed) return *fixed;
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

// ---------- данные ----------

struct DataStore {
    fs::path dir;
    std::string dirText;  // та же папка в виде текста для сообщений
    kk::AccessCore core;
    bool loaded = false;
    fs::file_time_type tAccess{}, tUsers{}, tHours{};

    static fs::file_time_type stamp(const fs::path& p) {
        std::error_code ec;
        const auto t = fs::last_write_time(p, ec);
        return ec ? fs::file_time_type::min() : t;
    }

    // Перечитывает файлы, только если они изменились: правки в CSV
    // вступают в силу без перезапуска программы.
    bool reloadIfChanged() {
        const fs::path pa = dir / makePath(kAccessFile);
        const fs::path pu = dir / makePath(kUsersFile);
        const fs::path ph = dir / makePath(kHoursFile);
        const auto a = stamp(pa), u = stamp(pu), h = stamp(ph);
        if (loaded && a == tAccess && u == tUsers && h == tHours) return true;

        std::ifstream fa(pa), fu(pu), fh(ph);
        if (!fa || !fu || !fh) {
            std::cerr << "Ошибка: не удалось открыть файлы базы в папке '" << dirText << "'.\n"
                      << "Нужны: " << kAccessFile << ", " << kUsersFile << ", " << kHoursFile << "\n";
            return false;  // прежние данные (если были) остаются в силе
        }

        kk::AccessCore next;
        const kk::LoadReport ra = next.loadAccessDb(fa, kAccessFile);
        const kk::LoadReport ru = next.loadUsers(fu, kUsersFile);
        const kk::LoadReport rh = next.loadSchedules(fh, kHoursFile);
        for (const auto* rep : {&ra, &ru, &rh}) {
            for (const std::string& w : rep->warnings) std::cerr << "Предупреждение: " << w << "\n";
        }
        core = std::move(next);
        tAccess = a;
        tUsers = u;
        tHours = h;
        std::cout << (loaded ? "[данные обновлены] " : "Загружено: ") << "пропусков " << ra.records
                  << ", владельцев " << ru.records << ", расписаний " << rh.records << "\n";
        loaded = true;
        return true;
    }
};

// ---------- обработка одного пропуска ----------

// Возвращает true, если доступ разрешён. Это и есть «сигнал True».
// На ESP32 именно здесь будет включаться замок:
//   if (granted) { digitalWrite(LOCK_PIN, HIGH); delay(5000); digitalWrite(LOCK_PIN, LOW); }
bool handleCard(const std::string& input, const kk::AccessCore& core, const std::tm& tm,
                const fs::path& logPath) {
    const kk::TimePoint tp{tm.tm_wday == 0 ? 7 : tm.tm_wday, tm.tm_hour * 60 + tm.tm_min};
    const kk::Decision d = core.check(input, tp);
    const bool granted = d.granted();

    const std::string uidShown = d.uid.empty() ? "(пусто)" : d.uid;
    const std::string nameShown = d.name.empty() ? "неизвестно" : d.name;

    if (granted) {
        std::cout << "доступ разрешен\n";
    } else {
        std::cout << "доступ запрещен: " << kk::AccessCore::reasonText(d.result) << "\n";
    }
    std::cout << "  пропуск " << uidShown << ", " << nameShown;
    if (!d.position.empty()) std::cout << " (" << d.position << ")";
    std::cout << "\n  сигнал: " << (granted ? "True" : "False") << "\n";

    // Запись в файл «данные о входе»: время | номер пропуска | имя | результат.
    std::ofstream log(logPath, std::ios::app);
    if (log) {
        log << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") << " | " << uidShown << " | " << nameShown << " | ";
        if (granted) {
            log << "успех\n";
        } else {
            log << "отказ (" << kk::AccessCore::reasonText(d.result) << ")\n";
        }
    } else {
        std::cerr << "Предупреждение: не удалось записать в файл журнала " << kLogFile << "\n";
    }
    return granted;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    std::string dataDir = "data";
    std::optional<std::tm> fixedTime;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--data-dir" && i + 1 < argc) {
            dataDir = argv[++i];
        } else if (a == "--time" && i + 1 < argc) {
            fixedTime = parseFixedTime(argv[++i]);
            if (!fixedTime) {
                std::cerr << "Время нужно задавать так: \"2026-12-01 10:30\"\n";
                return 2;
            }
        } else {
            std::cout << "Использование: " << argv[0] << " [--data-dir папка] [--time \"ГГГГ-ММ-ДД ЧЧ:ММ\"]\n";
            return (a == "--help" || a == "-h") ? 0 : 2;
        }
    }

    DataStore store;
    store.dir = makePath(dataDir);
    store.dirText = dataDir;
    if (!store.reloadIfChanged()) return 1;
    const fs::path logPath = store.dir / makePath(kLogFile);

    std::cout << "Приложите пропуск (введите его номер). Для выхода: выход\n";
    std::string line;
    while (true) {
        std::cout << "> " << std::flush;
        if (!std::getline(std::cin, line)) break;
        line = trim(line);
        if (line.empty()) continue;
        if (line == "выход" || line == "exit" || line == "q") break;

        store.reloadIfChanged();
        const std::tm now = currentTm(fixedTime);
        handleCard(line, store.core, now, logPath);
    }
    return 0;
}
