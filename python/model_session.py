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

class Session(Base):
    __tablename__ = "session"

    id = Column(Integer, primary_key=True, autoincrement=True, comment="ID")
    user = Column(Text, nullable=False)
    skey = Column(Text, nullable=False)
    expire = Column(DateTime, nullable=False)
    auth_type = Column(Text)
    created_at = Column(DateTime, server_default=func.current_timestamp())
    updated_at = Column(
        DateTime,
        server_default=func.current_timestamp(),
        onupdate=func.current_timestamp(),
    )


