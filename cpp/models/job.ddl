CREATE TABLE job (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    job_id TEXT NOT NULL,
    user TEXT NOT NULL,
    upload_id TEXT NOT NULL,
    type TEXT NOT NULL,
    params TEXT,
    status TEXT NOT NULL,
    message TEXT,
    runner_id TEXT,
    created_at TEXT NOT NULL,
    updated_at TEXT NOT NULL)
;
