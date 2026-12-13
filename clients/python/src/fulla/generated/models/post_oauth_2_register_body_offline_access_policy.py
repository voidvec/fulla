from enum import Enum


class PostOauth2RegisterBodyOfflineAccessPolicy(str, Enum):
    LEGACY = "legacy"
    STRICT = "strict"

    def __str__(self) -> str:
        return str(self.value)
