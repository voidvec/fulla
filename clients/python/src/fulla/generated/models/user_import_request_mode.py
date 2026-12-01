from enum import Enum


class UserImportRequestMode(str, Enum):
    PARTIAL = "partial"
    STRICT = "strict"

    def __str__(self) -> str:
        return str(self.value)
