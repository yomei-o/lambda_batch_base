CREATE TABLE user (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    user TEXT NOT NULL,
    password TEXT NOT NULL,
    type TEXT NOT NULL,
    company TEXT NOT NULL,
    enable TEXT NOT NULL,
    memo TEXT,
    nickname TEXT,
    auth_type TEXT,
    created_by TEXT,
    updated_by TEXT,
    created_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')),
    updated_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')))
;


