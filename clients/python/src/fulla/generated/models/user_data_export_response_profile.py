from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="UserDataExportResponseProfile")


@_attrs_define
class UserDataExportResponseProfile:
    """
    Attributes:
        sub (str | Unset):
        username (str | Unset):
        email (str | Unset):
        email_verified (bool | Unset):
        display_name (str | Unset):
        avatar_url (str | Unset):
        mfa_enabled (bool | Unset):
        created_at (str | Unset):
        updated_at (str | Unset):
    """

    sub: str | Unset = UNSET
    username: str | Unset = UNSET
    email: str | Unset = UNSET
    email_verified: bool | Unset = UNSET
    display_name: str | Unset = UNSET
    avatar_url: str | Unset = UNSET
    mfa_enabled: bool | Unset = UNSET
    created_at: str | Unset = UNSET
    updated_at: str | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        sub = self.sub

        username = self.username

        email = self.email

        email_verified = self.email_verified

        display_name = self.display_name

        avatar_url = self.avatar_url

        mfa_enabled = self.mfa_enabled

        created_at = self.created_at

        updated_at = self.updated_at

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if sub is not UNSET:
            field_dict["sub"] = sub
        if username is not UNSET:
            field_dict["username"] = username
        if email is not UNSET:
            field_dict["email"] = email
        if email_verified is not UNSET:
            field_dict["email_verified"] = email_verified
        if display_name is not UNSET:
            field_dict["display_name"] = display_name
        if avatar_url is not UNSET:
            field_dict["avatar_url"] = avatar_url
        if mfa_enabled is not UNSET:
            field_dict["mfa_enabled"] = mfa_enabled
        if created_at is not UNSET:
            field_dict["created_at"] = created_at
        if updated_at is not UNSET:
            field_dict["updated_at"] = updated_at

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        sub = d.pop("sub", UNSET)

        username = d.pop("username", UNSET)

        email = d.pop("email", UNSET)

        email_verified = d.pop("email_verified", UNSET)

        display_name = d.pop("display_name", UNSET)

        avatar_url = d.pop("avatar_url", UNSET)

        mfa_enabled = d.pop("mfa_enabled", UNSET)

        created_at = d.pop("created_at", UNSET)

        updated_at = d.pop("updated_at", UNSET)

        user_data_export_response_profile = cls(
            sub=sub,
            username=username,
            email=email,
            email_verified=email_verified,
            display_name=display_name,
            avatar_url=avatar_url,
            mfa_enabled=mfa_enabled,
            created_at=created_at,
            updated_at=updated_at,
        )

        user_data_export_response_profile.additional_properties = d
        return user_data_export_response_profile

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
