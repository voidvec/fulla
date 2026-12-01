from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="PostApiAdminRegistrationInvitationsBody")


@_attrs_define
class PostApiAdminRegistrationInvitationsBody:
    """
    Attributes:
        email (str | Unset): Optional bound address: only a registration with exactly this address may redeem.
        expires_in_hours (int | Unset): Validity window in hours (1-8760). Default: 48.
        max_uses (int | Unset): How many registrations may redeem the code (1-1000). Default: 1.
    """

    email: str | Unset = UNSET
    expires_in_hours: int | Unset = 48
    max_uses: int | Unset = 1
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        email = self.email

        expires_in_hours = self.expires_in_hours

        max_uses = self.max_uses

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if email is not UNSET:
            field_dict["email"] = email
        if expires_in_hours is not UNSET:
            field_dict["expires_in_hours"] = expires_in_hours
        if max_uses is not UNSET:
            field_dict["max_uses"] = max_uses

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        email = d.pop("email", UNSET)

        expires_in_hours = d.pop("expires_in_hours", UNSET)

        max_uses = d.pop("max_uses", UNSET)

        post_api_admin_registration_invitations_body = cls(
            email=email,
            expires_in_hours=expires_in_hours,
            max_uses=max_uses,
        )

        post_api_admin_registration_invitations_body.additional_properties = d
        return post_api_admin_registration_invitations_body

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
