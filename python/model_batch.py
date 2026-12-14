"""upload / job / project / project_job / oauth_state / oauth_token（C++ 版は cpp/models/*.ddl から作った model_*.h）

日時は UTC の "YYYY-MM-DD HH:MM:SS" 文字列で持つ（SQLite でも MySQL でも C++ と同じ形になるように）。
"""
from sqlalchemy import BigInteger, Column, Integer, Text

from database import Base


class Upload(Base):
    __tablename__ = "upload"
    id = Column(Integer, primary_key=True, autoincrement=True)
    upload_id = Column(Text, nullable=False)
    user = Column(Text, nullable=False)
    company = Column(Text)
    filename = Column(Text, nullable=False)
    s3key = Column(Text, nullable=False)
    size = Column(BigInteger, nullable=False)
    part_size = Column(BigInteger, nullable=False)
    mpu_id = Column(Text)
    status = Column(Text, nullable=False)
    created_at = Column(Text, nullable=False)
    updated_at = Column(Text, nullable=False)


class Job(Base):
    __tablename__ = "job"
    id = Column(Integer, primary_key=True, autoincrement=True)
    job_id = Column(Text, nullable=False)
    user = Column(Text, nullable=False)
    company = Column(Text)
    upload_id = Column(Text, nullable=False)
    type = Column(Text, nullable=False)
    params = Column(Text)
    status = Column(Text, nullable=False)
    message = Column(Text)
    runner_id = Column(Text)
    created_at = Column(Text, nullable=False)
    updated_at = Column(Text, nullable=False)


class OauthState(Base):
    __tablename__ = "oauth_state"
    id = Column(Integer, primary_key=True, autoincrement=True)
    state = Column(Text, nullable=False)
    ret = Column(Text)
    ticket = Column(Text)
    skey = Column(Text)
    user = Column(Text)
    expire = Column(Text, nullable=False)


class OauthToken(Base):
    __tablename__ = "oauth_token"
    id = Column(Integer, primary_key=True, autoincrement=True)
    user = Column(Text, nullable=False)
    provider = Column(Text, nullable=False)
    access_token = Column(Text, nullable=False)
    refresh_token = Column(Text)
    expire = Column(Text, nullable=False)
    updated_at = Column(Text, nullable=False)


class Project(Base):
    __tablename__ = "project"
    id = Column(Integer, primary_key=True, autoincrement=True)
    project_id = Column(Text, nullable=False)
    company = Column(Text, nullable=False)
    kind = Column(Text, nullable=False)
    name = Column(Text, nullable=False)
    user = Column(Text, nullable=False)
    status = Column(Text, nullable=False)
    created_at = Column(Text, nullable=False)
    updated_at = Column(Text, nullable=False)


class ProjectJob(Base):
    __tablename__ = "project_job"
    id = Column(Integer, primary_key=True, autoincrement=True)
    project_id = Column(Text, nullable=False)
    job_id = Column(Text, nullable=False)
