// access_core.h
// Логика проверки доступа. Не зависит от платформы: не печатает в консоль,
// не открывает файлы и не спрашивает системное время. Всё это делает main.cpp.
// Именно этот модуль потом переносится на ESP32 без изменений
// (там вместо std::istream подставляется чтение с SD-карты/LittleFS).
#pragma once

#include <cstddef>
#include <istream>
#include <string>
#include <unordered_map>
#include <vector>

namespace kk {

// Момент времени, на который проверяется пропуск.
struct TimePoint {
    int weekday = 1;  // 1 = понедельник ... 7 = воскресенье
    int minutes = 0;  // минуты от полуночи: 0..1439
};

// Рабочее время: интервал в течение суток и дни недели.
struct Schedule {
    int fromMin = 0;           // начало, минуты от полуночи
    int toMin = 0;             // конец, минуты от полуночи (до 1440)
    unsigned daysMask = 0x7F;  // бит 0 = понедельник ... бит 6 = воскресенье
};

// Запись базы данных: разрешение и название расписания для пропуска.
struct PassRecord {
    bool allowed = false;
    std::string schedule;
};

// Данные о владельце пропуска (из отдельного файла).
struct UserInfo {
    std::string name;
    std::string position;
};

enum class Result {
    Granted,          // доступ разрешён
    UnknownCard,      // пропуска нет в базе
    NotAllowed,       // в базе стоит запрет
    ScheduleMissing,  // у пропуска указано несуществующее расписание
    OutsideHours      // сейчас вне рабочего времени
};

struct Decision {
    Result result = Result::UnknownCard;
    std::string uid;       // нормализованный номер пропуска
    std::string name;      // пусто, если владельца нет в файле пользователей
    std::string position;
    bool granted() const { return result == Result::Granted; }
};

struct LoadReport {
    std::size_t records = 0;
    std::vector<std::string> warnings;  // замечания по строкам файла
};

class AccessCore {
public:
    // access_db.csv:   uid;allowed;schedule
    LoadReport loadAccessDb(std::istream& in, const std::string& label);
    // users.csv:       uid;username;password_hash;position
    // (столбец с паролем здесь не используется: проверяется только пропуск)
    LoadReport loadUsers(std::istream& in, const std::string& label);
    // work_hours.csv:  schedule;from;to;days
    LoadReport loadSchedules(std::istream& in, const std::string& label);

    Decision check(const std::string& rawUid, const TimePoint& now) const;

    // Убирает пробелы, двоеточия и дефисы, переводит буквы в верхний регистр.
    static std::string normalizeUid(const std::string& raw);
    static const char* reasonText(Result r);

private:
    std::unordered_map<std::string, PassRecord> passes_;
    std::unordered_map<std::string, UserInfo> users_;
    std::unordered_map<std::string, Schedule> schedules_;
};

}  // namespace kk
