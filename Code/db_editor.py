#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Редактор базы данных ключницы.

Работает с теми же тремя CSV-файлами, что и считыватель (разделитель ';', UTF-8):
  access_db.csv   - uid;allowed;schedule              (разрешение и расписание пропуска)
  users.csv       - uid;username;password_hash;position  (имя, пароль-хеш, должность)
  work_hours.csv  - schedule;from;to;days             (рабочее время)

Запуск:  python3 db_editor.py [папка_с_данными]     (по умолчанию ./data)

Файлы можно править и вручную в любом текстовом редакторе или Excel:
считыватель замечает изменения сам. Редактор нужен для удобства и
проверяет вводимые значения.
"""

import csv
import getpass
import hashlib
import re
import secrets
import sys
from pathlib import Path

ACCESS_FILE = "access_db.csv"
USERS_FILE = "users.csv"
HOURS_FILE = "work_hours.csv"

ACCESS_COLS = ["uid", "allowed", "schedule"]
USERS_COLS = ["uid", "username", "password_hash", "position"]
HOURS_COLS = ["schedule", "from", "to", "days"]

ACCESS_COMMENT = ["# База доступа: uid;allowed;schedule", "# allowed: 1 - разрешён, 0 - запрещён"]
USERS_COMMENT = ["# Владельцы пропусков: uid;username;password_hash;position"]
HOURS_COMMENT = [
    "# Рабочее время: schedule;from;to;days",
    "# from/to - ЧЧ:ММ; если from > to, интервал идёт через полночь; from = to - круглосуточно",
    "# days - дни недели: 1=пн ... 7=вс; примеры: 1-5 | 1,3,5 | * (все дни)",
]

PBKDF2_ITERATIONS = 200_000


# ----------------------------------------------------------------- таблицы

class Table:
    def __init__(self, path, columns, default_comments):
        self.path = Path(path)
        self.columns = columns
        self.comments = list(default_comments)
        self.rows = []

    def load(self):
        if not self.path.exists():
            return
        lines = self.path.read_text(encoding="utf-8-sig").splitlines()
        comments, body, seen_body = [], [], False
        for ln in lines:
            s = ln.strip()
            if not s:
                continue
            if s.startswith("#"):
                if not seen_body:
                    comments.append(ln)
                continue
            seen_body = True
            body.append(ln)
        if comments:
            self.comments = comments
        rows = []
        for i, fields in enumerate(csv.reader(body, delimiter=";")):
            fields = [f.strip() for f in fields]
            if i == 0 and fields and fields[0].lower() == self.columns[0]:
                continue  # строка-заголовок
            fields += [""] * (len(self.columns) - len(fields))
            rows.append(dict(zip(self.columns, fields[: len(self.columns)])))
        self.rows = rows

    def save(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self.path.with_name(self.path.name + ".tmp")
        with tmp.open("w", encoding="utf-8", newline="") as f:
            for c in self.comments:
                f.write(c.rstrip() + "\n")
            w = csv.writer(f, delimiter=";", lineterminator="\n")
            w.writerow(self.columns)
            for r in self.rows:
                w.writerow([r.get(c, "") for c in self.columns])
        tmp.replace(self.path)  # замена целиком: считыватель не увидит недописанный файл

    def find(self, key_col, value):
        for r in self.rows:
            if r[key_col] == value:
                return r
        return None


class Database:
    def __init__(self, folder):
        folder = Path(folder)
        self.access = Table(folder / ACCESS_FILE, ACCESS_COLS, ACCESS_COMMENT)
        self.users = Table(folder / USERS_FILE, USERS_COLS, USERS_COMMENT)
        self.hours = Table(folder / HOURS_FILE, HOURS_COLS, HOURS_COMMENT)
        for t in (self.access, self.users, self.hours):
            t.load()

    def save_all(self):
        for t in (self.access, self.users, self.hours):
            t.save()


# ------------------------------------------------------- проверка значений

def normalize_uid(s):
    return re.sub(r"[\s:\-]", "", s).upper()


def check_uid(s):
    if not s:
        return "Номер пропуска не может быть пустым."
    if not re.fullmatch(r"[0-9A-Z]+", s):
        return "Номер может содержать только цифры и латинские буквы."
    return None


def check_clock(s):
    m = re.fullmatch(r"(\d{1,2}):(\d{2})", s)
    if not m:
        return "Время нужно вводить как ЧЧ:ММ, например 08:30."
    h, mi = int(m.group(1)), int(m.group(2))
    if h > 24 or mi > 59 or (h == 24 and mi != 0):
        return "Часы 0-24, минуты 0-59 (24:00 допустимо как конец суток)."
    return None


def check_days(s):
    s = s.strip()
    if s in ("", "*"):
        return None
    for tok in s.split(","):
        m = re.fullmatch(r"\s*([1-7])\s*(?:-\s*([1-7]))?\s*", tok)
        if not m:
            return "Дни: 1-7 (1=пн), через запятую или диапазоном, например 1-5 или 1,3,5; * = все."
    return None


def make_password_hash(password):
    """Пароль хранится только в виде соленого хеша PBKDF2-SHA256."""
    if not password:
        return ""
    salt = secrets.token_bytes(16)
    digest = hashlib.pbkdf2_hmac("sha256", password.encode("utf-8"), salt, PBKDF2_ITERATIONS)
    return f"pbkdf2_sha256${PBKDF2_ITERATIONS}${salt.hex()}${digest.hex()}"


def verify_password(password, stored):
    try:
        algo, iters, salt_hex, hash_hex = stored.split("$")
        if algo != "pbkdf2_sha256":
            return False
        digest = hashlib.pbkdf2_hmac("sha256", password.encode("utf-8"), bytes.fromhex(salt_hex), int(iters))
        return secrets.compare_digest(digest.hex(), hash_hex)
    except ValueError:
        return False


# -------------------------------------------------------------- ввод-вывод

def ask(prompt, default=None, validator=None):
    while True:
        suffix = f" [{default}]" if default not in (None, "") else ""
        raw = input(f"{prompt}{suffix}: ").strip()
        if raw == "" and default is not None:
            raw = default
        if validator:
            err = validator(raw)
            if err:
                print("  ! " + err)
                continue
        return raw


def ask_yes_no(prompt, default=True):
    d = "да" if default else "нет"
    while True:
        raw = input(f"{prompt} (да/нет) [{d}]: ").strip().lower()
        if raw == "":
            return default
        if raw in ("да", "д", "y", "yes", "1"):
            return True
        if raw in ("нет", "н", "n", "no", "0"):
            return False
        print("  ! Ответьте «да» или «нет».")


def pick_schedule(db, default=None):
    names = [r["schedule"] for r in db.hours.rows]
    if not names:
        print("  ! Нет ни одного расписания. Сначала создайте его в разделе «Рабочее время».")
        return None
    print("  Доступные расписания: " + ", ".join(names))
    return ask("  Расписание", default,
               lambda s: None if s in names else "Такого расписания нет в списке.")


def show_passes(db):
    if not db.access.rows:
        print("  (база пуста)")
        return
    print(f"  {'uid':<18}{'разреш.':<9}{'расписание':<14}{'имя':<24}должность")
    for r in db.access.rows:
        u = db.users.find("uid", r["uid"]) or {}
        allowed = "да" if r["allowed"] in ("1", "true", "yes", "да") else "нет"
        print(f"  {r['uid']:<18}{allowed:<9}{r['schedule']:<14}{u.get('username', '-'):<24}{u.get('position', '')}")


def show_schedules(db):
    if not db.hours.rows:
        print("  (расписаний нет)")
        return
    print(f"  {'название':<16}{'с':<8}{'до':<8}дни")
    for r in db.hours.rows:
        print(f"  {r['schedule']:<16}{r['from']:<8}{r['to']:<8}{r['days'] or '*'}")


# ------------------------------------------------------------------ пропуска

def add_pass(db):
    uid = normalize_uid(ask("Номер пропуска", validator=lambda s: check_uid(normalize_uid(s))))
    if db.access.find("uid", uid):
        print("  ! Такой пропуск уже есть. Используйте «Изменить».")
        return
    schedule = pick_schedule(db)
    if schedule is None:
        return
    name = ask("Имя пользователя", validator=lambda s: None if s else "Имя не может быть пустым.")
    position = ask("Должность", default="")
    password = getpass.getpass("Пароль (можно пустой): ")
    allowed = ask_yes_no("Доступ разрешён?", True)
    db.access.rows.append({"uid": uid, "allowed": "1" if allowed else "0", "schedule": schedule})
    db.users.rows.append({"uid": uid, "username": name, "password_hash": make_password_hash(password),
                          "position": position})
    db.save_all()
    print(f"  Добавлен пропуск {uid} ({name}).")


def edit_pass(db):
    uid = normalize_uid(ask("Номер пропуска"))
    acc = db.access.find("uid", uid)
    if not acc:
        print("  ! Такого пропуска нет.")
        return
    usr = db.users.find("uid", uid)
    if not usr:
        usr = {"uid": uid, "username": "", "password_hash": "", "position": ""}
        db.users.rows.append(usr)
    while True:
        print(f"\n  Пропуск {uid}: {usr['username'] or '-'} ({usr['position'] or '-'}), "
              f"разрешение={'да' if acc['allowed'] == '1' else 'нет'}, расписание={acc['schedule']}")
        print("  1) разрешение  2) расписание  3) имя  4) должность  5) пароль  0) назад")
        c = input("  Что менять: ").strip()
        if c == "0":
            break
        elif c == "1":
            acc["allowed"] = "1" if ask_yes_no("  Доступ разрешён?", acc["allowed"] == "1") else "0"
        elif c == "2":
            s = pick_schedule(db, acc["schedule"])
            if s is not None:
                acc["schedule"] = s
        elif c == "3":
            usr["username"] = ask("  Имя", usr["username"], lambda s: None if s else "Имя не может быть пустым.")
        elif c == "4":
            usr["position"] = ask("  Должность", usr["position"])
        elif c == "5":
            usr["password_hash"] = make_password_hash(getpass.getpass("  Новый пароль: "))
        else:
            print("  ! Выберите пункт из списка.")
            continue
        db.save_all()
        print("  Сохранено.")


def delete_pass(db):
    uid = normalize_uid(ask("Номер пропуска"))
    if not db.access.find("uid", uid) and not db.users.find("uid", uid):
        print("  ! Такого пропуска нет.")
        return
    if ask_yes_no(f"  Удалить пропуск {uid} и данные владельца?", False):
        db.access.rows = [r for r in db.access.rows if r["uid"] != uid]
        db.users.rows = [r for r in db.users.rows if r["uid"] != uid]
        db.save_all()
        print("  Удалено.")


# -------------------------------------------------------------- расписания

def edit_schedule(db):
    name = ask("Название расписания (латиницей, без пробелов)",
               validator=lambda s: None if re.fullmatch(r"[\w\-]+", s) else "Допустимы буквы, цифры, _ и -.")
    row = db.hours.find("schedule", name)
    new = row is None
    if new:
        row = {"schedule": name, "from": "", "to": "", "days": "1-5"}
    row["from"] = ask("  Начало (ЧЧ:ММ)", row["from"], check_clock)
    row["to"] = ask("  Конец (ЧЧ:ММ)", row["to"], check_clock)
    row["days"] = ask("  Дни недели (1=пн ... 7=вс; пример 1-5; * = все)", row["days"] or "*", check_days)
    if new:
        db.hours.rows.append(row)
    db.save_all()
    print("  Сохранено.")


def delete_schedule(db):
    name = ask("Название расписания")
    if not db.hours.find("schedule", name):
        print("  ! Такого расписания нет.")
        return
    used = [r["uid"] for r in db.access.rows if r["schedule"] == name]
    if used:
        print(f"  ! Расписание используется пропусками: {', '.join(used)}. Сначала смените его им.")
        return
    if ask_yes_no(f"  Удалить расписание {name}?", False):
        db.hours.rows = [r for r in db.hours.rows if r["schedule"] != name]
        db.save_all()
        print("  Удалено.")


# ---------------------------------------------------------------- проверка

def validate(db):
    problems = 0
    schedules = {r["schedule"] for r in db.hours.rows}
    users = {r["uid"] for r in db.users.rows}
    for r in db.access.rows:
        if r["schedule"] not in schedules:
            print(f"  ! Пропуск {r['uid']}: расписание «{r['schedule']}» не существует (доступ будет закрыт).")
            problems += 1
        if r["uid"] not in users:
            print(f"  ! Пропуск {r['uid']}: нет записи о владельце в {USERS_FILE}.")
            problems += 1
    access = {r["uid"] for r in db.access.rows}
    for u in users - access:
        print(f"  ! В {USERS_FILE} есть {u}, но его нет в {ACCESS_FILE} (доступа не будет).")
        problems += 1
    for r in db.hours.rows:
        for err in (check_clock(r["from"]), check_clock(r["to"]), check_days(r["days"])):
            if err:
                print(f"  ! Расписание {r['schedule']}: {err}")
                problems += 1
    print("  Проблем не найдено." if problems == 0 else f"  Найдено проблем: {problems}.")


# -------------------------------------------------------------------- меню

MENU = """
=== Редактор базы ключницы ===
 1) Список пропусков
 2) Добавить пропуск
 3) Изменить пропуск
 4) Удалить пропуск
 5) Рабочее время: список
 6) Рабочее время: добавить / изменить
 7) Рабочее время: удалить
 8) Проверить данные на ошибки
 0) Выход"""


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else "data"
    db = Database(folder)
    actions = {
        "1": show_passes, "2": add_pass, "3": edit_pass, "4": delete_pass,
        "5": show_schedules, "6": edit_schedule, "7": delete_schedule, "8": validate,
    }
    print(f"Папка данных: {Path(folder).resolve()}")
    while True:
        print(MENU)
        try:
            choice = input("Выбор: ").strip()
        except EOFError:
            break
        if choice == "0":
            break
        action = actions.get(choice)
        if action:
            action(db)
        else:
            print("  ! Выберите пункт из списка.")


if __name__ == "__main__":
    main()
