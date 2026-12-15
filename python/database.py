"""DB の接続（C++ 版は cpp/main/database.h）

既定は SQLite（SQLITE_PATH、既定 ./test_db.db）。MySQL にするときは環境変数で:
    DB_ENGINE=mysql RDS_PROXY_HOST=... USER_NAME=... PASSWORD=... DB_NAME=... [DB_PORT=3306] [DB_TLS=1]
または DATABASE_URL をそのまま。パスワード等をソースに書かないこと。
"""
import os
import ssl

from sqlalchemy import create_engine
from sqlalchemy.orm import declarative_base, sessionmaker


def _url() -> str:
    if os.environ.get("DATABASE_URL"):
        return os.environ["DATABASE_URL"]
    if os.environ.get("DB_ENGINE", "sqlite") == "mysql" or os.environ.get("RDS_PROXY_HOST"):
        user = os.environ.get("USER_NAME", "")
        pw = os.environ.get("PASSWORD", "")
        host = os.environ.get("RDS_PROXY_HOST", "")
        port = os.environ.get("DB_PORT", "3306")
        name = os.environ.get("DB_NAME", "")
        from urllib.parse import quote_plus
        return "mysql+pymysql://%s:%s@%s:%s/%s?charset=utf8mb4" % (quote_plus(user), quote_plus(pw), host, port, name)
    return "sqlite:///" + os.environ.get("SQLITE_PATH", "test_db.db")


SQLALCHEMY_DATABASE_URL = _url()

# 接続は少なく（既定は常時 1 本、混んだときだけ 2 本まで）。小さい RDS は上限が約 60 で、
# Lambda のインスタンスごとに張るので、既定の 5 + 10 本ではすぐ「Too many connections」になる
_kw = {"pool_pre_ping": True, "pool_recycle": int(os.environ.get("DB_POOL_RECYCLE", "240")),
       "pool_size": int(os.environ.get("DB_POOL_SIZE", "1")), "max_overflow": int(os.environ.get("DB_MAX_OVERFLOW", "1"))}
if SQLALCHEMY_DATABASE_URL.startswith("sqlite"):
    # SQLite はスレッド間で接続を共有できないので check_same_thread を切る
    _kw = {"connect_args": {"check_same_thread": False}}
elif os.environ.get("DB_TLS") == "1":
    _kw["connect_args"] = {"ssl": ssl.create_default_context()}

engine = create_engine(SQLALCHEMY_DATABASE_URL, **_kw)
SessionLocal = sessionmaker(autocommit=False, autoflush=False, bind=engine)

Base = declarative_base()

print("database:", SQLALCHEMY_DATABASE_URL.split("@")[-1] if "@" in SQLALCHEMY_DATABASE_URL else SQLALCHEMY_DATABASE_URL)
