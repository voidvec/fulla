from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar, cast

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..models.user_import_request_mode import UserImportRequestMode
from ..types import UNSET, Unset

T = TypeVar("T", bound="UserImportRequest")


@_attrs_define
class UserImportRequest:
    """P2-5b: CSV bulk user import request. The csv field carries an RFC 4180 document (header row + data rows; username
    required, email / password / must_change_password / roles optional). Caps: 2 MiB and 2000 data rows per request.

        Attributes:
            csv (str): The CSV document (UTF-8 with optional BOM; LF / CRLF / CR line endings).
            mode (UserImportRequestMode | Unset): partial writes every importable row; strict refuses the whole import
                before any write when any row would be skipped or fail, and writes all rows in one transaction. Default:
                UserImportRequestMode.PARTIAL.
            default_roles (list[str] | Unset): Roles applied to rows without a roles cell; every named role must exist.
            email_verified (bool | Unset):  Default: False.
    """

    csv: str
    mode: UserImportRequestMode | Unset = UserImportRequestMode.PARTIAL
    default_roles: list[str] | Unset = UNSET
    email_verified: bool | Unset = False
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        csv = self.csv

        mode: str | Unset = UNSET
        if not isinstance(self.mode, Unset):
            mode = self.mode.value

        default_roles: list[str] | Unset = UNSET
        if not isinstance(self.default_roles, Unset):
            default_roles = self.default_roles

        email_verified = self.email_verified

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "csv": csv,
            }
        )
        if mode is not UNSET:
            field_dict["mode"] = mode
        if default_roles is not UNSET:
            field_dict["default_roles"] = default_roles
        if email_verified is not UNSET:
            field_dict["email_verified"] = email_verified

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        csv = d.pop("csv")

        _mode = d.pop("mode", UNSET)
        mode: UserImportRequestMode | Unset
        if isinstance(_mode, Unset):
            mode = UNSET
        else:
            mode = UserImportRequestMode(_mode)

        default_roles = cast(list[str], d.pop("default_roles", UNSET))

        email_verified = d.pop("email_verified", UNSET)

        user_import_request = cls(
            csv=csv,
            mode=mode,
            default_roles=default_roles,
            email_verified=email_verified,
        )

        user_import_request.additional_properties = d
        return user_import_request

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
