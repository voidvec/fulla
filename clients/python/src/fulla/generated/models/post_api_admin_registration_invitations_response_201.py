from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="PostApiAdminRegistrationInvitationsResponse201")


@_attrs_define
class PostApiAdminRegistrationInvitationsResponse201:
    """
    Attributes:
        code (str): The raw invitation code (returned once).
        expires_at (str):
        id (int):
        max_uses (int):
        email (str | Unset):
        message (str | Unset):
    """

    code: str
    expires_at: str
    id: int
    max_uses: int
    email: str | Unset = UNSET
    message: str | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        code = self.code

        expires_at = self.expires_at

        id = self.id

        max_uses = self.max_uses

        email = self.email

        message = self.message

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "code": code,
                "expires_at": expires_at,
                "id": id,
                "max_uses": max_uses,
            }
        )
        if email is not UNSET:
            field_dict["email"] = email
        if message is not UNSET:
            field_dict["message"] = message

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        code = d.pop("code")

        expires_at = d.pop("expires_at")

        id = d.pop("id")

        max_uses = d.pop("max_uses")

        email = d.pop("email", UNSET)

        message = d.pop("message", UNSET)

        post_api_admin_registration_invitations_response_201 = cls(
            code=code,
            expires_at=expires_at,
            id=id,
            max_uses=max_uses,
            email=email,
            message=message,
        )

        post_api_admin_registration_invitations_response_201.additional_properties = d
        return post_api_admin_registration_invitations_response_201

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
