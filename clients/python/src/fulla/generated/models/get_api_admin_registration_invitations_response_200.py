from __future__ import annotations

from collections.abc import Mapping
from typing import TYPE_CHECKING, Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

if TYPE_CHECKING:
    from ..models.get_api_admin_registration_invitations_response_200_invitations_item import (
        GetApiAdminRegistrationInvitationsResponse200InvitationsItem,
    )


T = TypeVar("T", bound="GetApiAdminRegistrationInvitationsResponse200")


@_attrs_define
class GetApiAdminRegistrationInvitationsResponse200:
    """
    Attributes:
        invitations (list[GetApiAdminRegistrationInvitationsResponse200InvitationsItem] | Unset):
        status (str | Unset):
        total (int | Unset):
    """

    invitations: list[GetApiAdminRegistrationInvitationsResponse200InvitationsItem] | Unset = UNSET
    status: str | Unset = UNSET
    total: int | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        invitations: list[dict[str, Any]] | Unset = UNSET
        if not isinstance(self.invitations, Unset):
            invitations = []
            for invitations_item_data in self.invitations:
                invitations_item = invitations_item_data.to_dict()
                invitations.append(invitations_item)

        status = self.status

        total = self.total

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if invitations is not UNSET:
            field_dict["invitations"] = invitations
        if status is not UNSET:
            field_dict["status"] = status
        if total is not UNSET:
            field_dict["total"] = total

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        from ..models.get_api_admin_registration_invitations_response_200_invitations_item import (
            GetApiAdminRegistrationInvitationsResponse200InvitationsItem,
        )

        d = dict(src_dict)
        _invitations = d.pop("invitations", UNSET)
        invitations: list[GetApiAdminRegistrationInvitationsResponse200InvitationsItem] | Unset = UNSET
        if _invitations is not UNSET:
            invitations = []
            for invitations_item_data in _invitations:
                invitations_item = GetApiAdminRegistrationInvitationsResponse200InvitationsItem.from_dict(
                    invitations_item_data
                )

                invitations.append(invitations_item)

        status = d.pop("status", UNSET)

        total = d.pop("total", UNSET)

        get_api_admin_registration_invitations_response_200 = cls(
            invitations=invitations,
            status=status,
            total=total,
        )

        get_api_admin_registration_invitations_response_200.additional_properties = d
        return get_api_admin_registration_invitations_response_200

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
