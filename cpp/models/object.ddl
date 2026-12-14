CREATE TABLE object (
    id INTEGER PRIMARY KEY AUTOINCREMENT,

    guid TEXT NOT NULL,
    parent_guid TEXT NOT NULL,
    type TEXT NOT NULL,
    subtype TEXT NOT NULL,
    enable TEXT NOT NULL,
    role TEXT ,
    name TEXT,
    memo TEXT,
    val0 MEDIUMTEXT ,
    val1 MEDIUMTEXT ,
    val2 MEDIUMTEXT ,
    val3 MEDIUMTEXT ,

    created_by TEXT,
    updated_by TEXT,
    created_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')),
    updated_at TEXT NOT NULL DEFAULT (DATETIME('now', 'localtime')))
;


