from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar, cast

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..models.delegation_policy_delegation_mode import DelegationPolicyDelegationMode
from ..types import UNSET, Unset

T = TypeVar("T", bound="DelegationPolicy")


@_attrs_define
class DelegationPolicy:
    """Explicit RFC 8693 delegation policy controlling token exchange for a confidential client.

    Attributes:
        id (int):
        actor_client_id (str):
        allowed_subject_audiences (list[str]):
        allowed_target_resources (list[str]):
        allowed_scopes (str):
        max_ttl_seconds (int):
        delegation_mode (DelegationPolicyDelegationMode):
        enabled (bool):
        org_id (int | None | Unset):
        description (str | Unset):
    """

    id: int
    actor_client_id: str
    allowed_subject_audiences: list[str]
    allowed_target_resources: list[str]
    allowed_scopes: str
    max_ttl_seconds: int
    delegation_mode: DelegationPolicyDelegationMode
    enabled: bool
    org_id: int | None | Unset = UNSET
    description: str | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        id = self.id

        actor_client_id = self.actor_client_id

        allowed_subject_audiences = self.allowed_subject_audiences

        allowed_target_resources = self.allowed_target_resources

        allowed_scopes = self.allowed_scopes

        max_ttl_seconds = self.max_ttl_seconds

        delegation_mode = self.delegation_mode.value

        enabled = self.enabled

        org_id: int | None | Unset
        if isinstance(self.org_id, Unset):
            org_id = UNSET
        else:
            org_id = self.org_id

        description = self.description

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "id": id,
                "actor_client_id": actor_client_id,
                "allowed_subject_audiences": allowed_subject_audiences,
                "allowed_target_resources": allowed_target_resources,
                "allowed_scopes": allowed_scopes,
                "max_ttl_seconds": max_ttl_seconds,
                "delegation_mode": delegation_mode,
                "enabled": enabled,
            }
        )
        if org_id is not UNSET:
            field_dict["org_id"] = org_id
        if description is not UNSET:
            field_dict["description"] = description

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        id = d.pop("id")

        actor_client_id = d.pop("actor_client_id")

        allowed_subject_audiences = cast(list[str], d.pop("allowed_subject_audiences"))

        allowed_target_resources = cast(list[str], d.pop("allowed_target_resources"))

        allowed_scopes = d.pop("allowed_scopes")

        max_ttl_seconds = d.pop("max_ttl_seconds")

        delegation_mode = DelegationPolicyDelegationMode(d.pop("delegation_mode"))

        enabled = d.pop("enabled")

        def _parse_org_id(data: object) -> int | None | Unset:
            if data is None:
                return data
            if isinstance(data, Unset):
                return data
            return cast(int | None | Unset, data)

        org_id = _parse_org_id(d.pop("org_id", UNSET))

        description = d.pop("description", UNSET)

        delegation_policy = cls(
            id=id,
            actor_client_id=actor_client_id,
            allowed_subject_audiences=allowed_subject_audiences,
            allowed_target_resources=allowed_target_resources,
            allowed_scopes=allowed_scopes,
            max_ttl_seconds=max_ttl_seconds,
            delegation_mode=delegation_mode,
            enabled=enabled,
            org_id=org_id,
            description=description,
        )

        delegation_policy.additional_properties = d
        return delegation_policy

    @property
    def additional_keys(self) -> list[str]:
        return list(self.additional_properties.keys())

    def __getitem__(self, key: str) -> Any:
        return self.additional_properties[key]

    def __setitem__(self, key: str, value: Any) -> None:
        self.additional_properties[key] = value

    def __delitem__(self, key: str) -> None:
        del self.additional_properties[key]

    def __contains__(self, key: str) -> bool:
        return key in self.additional_properties
