from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="GetApiAdminRegistrationInvitationsResponse200InvitationsItem")


@_attrs_define
class GetApiAdminRegistrationInvitationsResponse200InvitationsItem:
    """
    Attributes:
        created_at (str | Unset):
        email (str | Unset):
        expires_at (str | Unset):
        id (int | Unset):
        max_uses (int | Unset):
        revoked (bool | Unset):
        used_at (str | Unset):
        used_count (int | Unset):
    """

    created_at: str | Unset = UNSET
    email: str | Unset = UNSET
    expires_at: str | Unset = UNSET
    id: int | Unset = UNSET
    max_uses: int | Unset = UNSET
    revoked: bool | Unset = UNSET
    used_at: str | Unset = UNSET
    used_count: int | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        created_at = self.created_at

        email = self.email

        expires_at = self.expires_at

        id = self.id

        max_uses = self.max_uses

        revoked = self.revoked

        used_at = self.used_at

        used_count = self.used_count

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if created_at is not UNSET:
            field_dict["created_at"] = created_at
        if email is not UNSET:
            field_dict["email"] = email
        if expires_at is not UNSET:
            field_dict["expires_at"] = expires_at
        if id is not UNSET:
            field_dict["id"] = id
        if max_uses is not UNSET:
            field_dict["max_uses"] = max_uses
        if revoked is not UNSET:
            field_dict["revoked"] = revoked
        if used_at is not UNSET:
            field_dict["used_at"] = used_at
        if used_count is not UNSET:
            field_dict["used_count"] = used_count

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        created_at = d.pop("created_at", UNSET)

        email = d.pop("email", UNSET)

        expires_at = d.pop("expires_at", UNSET)

        id = d.pop("id", UNSET)

        max_uses = d.pop("max_uses", UNSET)

        revoked = d.pop("revoked", UNSET)

        used_at = d.pop("used_at", UNSET)

        used_count = d.pop("used_count", UNSET)

        get_api_admin_registration_invitations_response_200_invitations_item = cls(
            created_at=created_at,
            email=email,
            expires_at=expires_at,
            id=id,
            max_uses=max_uses,
            revoked=revoked,
            used_at=used_at,
            used_count=used_count,
        )

        get_api_admin_registration_invitations_response_200_invitations_item.additional_properties = d
        return get_api_admin_registration_invitations_response_200_invitations_item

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
