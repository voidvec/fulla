from enum import Enum


class UserImportReportMode(str, Enum):
    PARTIAL = "partial"
    STRICT = "strict"

    def __str__(self) -> str:
        return str(self.value)
