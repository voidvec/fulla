from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="UserDataExportResponseSessionsItem")


@_attrs_define
class UserDataExportResponseSessionsItem:
    """
    Attributes:
        session_id_prefix (str | Unset):
        ip_address (str | Unset):
        user_agent (str | Unset):
        amr (str | Unset):
        created_at (int | Unset):
        last_seen_at (int | Unset):
        expires_at (int | Unset):
    """

    session_id_prefix: str | Unset = UNSET
    ip_address: str | Unset = UNSET
    user_agent: str | Unset = UNSET
    amr: str | Unset = UNSET
    created_at: int | Unset = UNSET
    last_seen_at: int | Unset = UNSET
    expires_at: int | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        session_id_prefix = self.session_id_prefix

        ip_address = self.ip_address

        user_agent = self.user_agent

        amr = self.amr

        created_at = self.created_at

        last_seen_at = self.last_seen_at

        expires_at = self.expires_at

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if session_id_prefix is not UNSET:
            field_dict["session_id_prefix"] = session_id_prefix
        if ip_address is not UNSET:
            field_dict["ip_address"] = ip_address
        if user_agent is not UNSET:
            field_dict["user_agent"] = user_agent
        if amr is not UNSET:
            field_dict["amr"] = amr
        if created_at is not UNSET:
            field_dict["created_at"] = created_at
        if last_seen_at is not UNSET:
            field_dict["last_seen_at"] = last_seen_at
        if expires_at is not UNSET:
            field_dict["expires_at"] = expires_at

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        session_id_prefix = d.pop("session_id_prefix", UNSET)

        ip_address = d.pop("ip_address", UNSET)

        user_agent = d.pop("user_agent", UNSET)

        amr = d.pop("amr", UNSET)

        created_at = d.pop("created_at", UNSET)

        last_seen_at = d.pop("last_seen_at", UNSET)

        expires_at = d.pop("expires_at", UNSET)

        user_data_export_response_sessions_item = cls(
            session_id_prefix=session_id_prefix,
            ip_address=ip_address,
            user_agent=user_agent,
            amr=amr,
            created_at=created_at,
            last_seen_at=last_seen_at,
            expires_at=expires_at,
        )

        user_data_export_response_sessions_item.additional_properties = d
        return user_data_export_response_sessions_item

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
