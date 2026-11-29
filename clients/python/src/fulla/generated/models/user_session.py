from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

T = TypeVar("T", bound="UserSession")


@_attrs_define
class UserSession:
    """
    Attributes:
        session_id (str):
        ip_address (str):
        user_agent (str):
        amr (str):
        auth_time (int):
        created_at (int):
        last_seen_at (int):
        expires_at (int):
        is_current (bool):
    """

    session_id: str
    ip_address: str
    user_agent: str
    amr: str
    auth_time: int
    created_at: int
    last_seen_at: int
    expires_at: int
    is_current: bool
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        session_id = self.session_id

        ip_address = self.ip_address

        user_agent = self.user_agent

        amr = self.amr

        auth_time = self.auth_time

        created_at = self.created_at

        last_seen_at = self.last_seen_at

        expires_at = self.expires_at

        is_current = self.is_current

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "session_id": session_id,
                "ip_address": ip_address,
                "user_agent": user_agent,
                "amr": amr,
                "auth_time": auth_time,
                "created_at": created_at,
                "last_seen_at": last_seen_at,
                "expires_at": expires_at,
                "is_current": is_current,
            }
        )

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        session_id = d.pop("session_id")

        ip_address = d.pop("ip_address")

        user_agent = d.pop("user_agent")

        amr = d.pop("amr")

        auth_time = d.pop("auth_time")

        created_at = d.pop("created_at")

        last_seen_at = d.pop("last_seen_at")

        expires_at = d.pop("expires_at")

        is_current = d.pop("is_current")

        user_session = cls(
            session_id=session_id,
            ip_address=ip_address,
            user_agent=user_agent,
            amr=amr,
            auth_time=auth_time,
            created_at=created_at,
            last_seen_at=last_seen_at,
            expires_at=expires_at,
            is_current=is_current,
        )

        user_session.additional_properties = d
        return user_session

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
