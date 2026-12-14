from enum import Enum


class DelegationPolicyInputDelegationMode(str, Enum):
    DELEGATION = "delegation"

    def __str__(self) -> str:
        return str(self.value)
