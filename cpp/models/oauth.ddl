CREATE TABLE oauth_state (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    state TEXT NOT NULL,
    ret TEXT,
    ticket TEXT,
    skey TEXT,
    user TEXT,
    expire TEXT NOT NULL)
;
CREATE TABLE oauth_token (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    user TEXT NOT NULL,
    provider TEXT NOT NULL,
    access_token TEXT NOT NULL,
    refresh_token TEXT,
    expire TEXT NOT NULL,
    updated_at TEXT NOT NULL)
;
