from enum import Enum


class DelegationPolicyDelegationMode(str, Enum):
    DELEGATION = "delegation"

    def __str__(self) -> str:
        return str(self.value)
