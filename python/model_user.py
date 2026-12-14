from sqlalchemy import (
    Column,
    Integer,
    Text,
    String,
    Date,
    Time,
    DateTime,
    TIMESTAMP,
    func,
    create_engine,
)
from sqlalchemy.orm import relationship
from database import Base


class User(Base):
    __tablename__ = "user"

    id = Column(Integer, primary_key=True, autoincrement=True, comment="ID")
    user = Column(Text, nullable=False)
    password = Column(Text, nullable=False)
    type = Column(Text, nullable=False)
    company = Column(Text, nullable=False)
    enable = Column(Text, nullable=False)
    memo = Column(Text)
    nickname = Column(Text)
    auth_type = Column(Text)
    created_by = Column(Text)
    updated_by = Column(Text)
    created_at = Column(DateTime, server_default=func.current_timestamp())
    updated_at = Column(
        DateTime,
        server_default=func.current_timestamp(),
        onupdate=func.current_timestamp(),
    )

