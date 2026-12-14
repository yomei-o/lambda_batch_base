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
from sqlalchemy.dialects.mysql import MEDIUMTEXT
from sqlalchemy.orm import relationship
from database import Base

# val* には画像データの JSON も入れるため、MySQL では MEDIUMTEXT (16MB) を使う。
# TEXT は 64KB しか入らない。SQLite は型名に関係なく上限が大きいので Text のまま。
MediumText = Text().with_variant(MEDIUMTEXT(), "mysql")


class Object(Base):
    __tablename__ = "object"

    id = Column(Integer, primary_key=True, autoincrement=True, comment="ID")

    guid = Column(Text, nullable=False)
    parent_guid = Column(Text, nullable=False)
    type = Column(Text, nullable=False)
    subtype = Column(Text, nullable=False)
    enable = Column(Text, nullable=False)
    role = Column(Text)
    name = Column(Text)
    memo = Column(Text)
    val0 = Column(MediumText)
    val1 = Column(MediumText)
    val2 = Column(MediumText)
    val3 = Column(MediumText)
    created_by = Column(Text)
    updated_by = Column(Text)
    created_at = Column(DateTime, server_default=func.current_timestamp())
    updated_at = Column(
        DateTime,
        server_default=func.current_timestamp(),
        onupdate=func.current_timestamp(),
    )

