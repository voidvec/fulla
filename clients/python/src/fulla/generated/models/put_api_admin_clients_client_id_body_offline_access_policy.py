from enum import Enum


class PutApiAdminClientsClientIdBodyOfflineAccessPolicy(str, Enum):
    LEGACY = "legacy"
    STRICT = "strict"

    def __str__(self) -> str:
        return str(self.value)
