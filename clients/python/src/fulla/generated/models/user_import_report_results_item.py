from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar, cast

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..models.user_import_report_results_item_status import UserImportReportResultsItemStatus
from ..types import UNSET, Unset

T = TypeVar("T", bound="UserImportReportResultsItem")


@_attrs_define
class UserImportReportResultsItem:
    """
    Attributes:
        line (int | Unset): 1-based physical line of the row in the CSV document.
        username (str | Unset):
        status (UserImportReportResultsItemStatus | Unset):
        code (str | Unset): Error_Catalog code for skipped / failed rows.
        message (str | Unset): Human-readable reason; never carries a password value.
        user_id (int | Unset):
        temp_password (str | Unset):
        roles_assigned (list[str] | Unset):
        roles_failed (list[str] | Unset):
    """

    line: int | Unset = UNSET
    username: str | Unset = UNSET
    status: UserImportReportResultsItemStatus | Unset = UNSET
    code: str | Unset = UNSET
    message: str | Unset = UNSET
    user_id: int | Unset = UNSET
    temp_password: str | Unset = UNSET
    roles_assigned: list[str] | Unset = UNSET
    roles_failed: list[str] | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        line = self.line

        username = self.username

        status: str | Unset = UNSET
        if not isinstance(self.status, Unset):
            status = self.status.value

        code = self.code

        message = self.message

        user_id = self.user_id

        temp_password = self.temp_password

        roles_assigned: list[str] | Unset = UNSET
        if not isinstance(self.roles_assigned, Unset):
            roles_assigned = self.roles_assigned

        roles_failed: list[str] | Unset = UNSET
        if not isinstance(self.roles_failed, Unset):
            roles_failed = self.roles_failed

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if line is not UNSET:
            field_dict["line"] = line
        if username is not UNSET:
            field_dict["username"] = username
        if status is not UNSET:
            field_dict["status"] = status
        if code is not UNSET:
            field_dict["code"] = code
        if message is not UNSET:
            field_dict["message"] = message
        if user_id is not UNSET:
            field_dict["user_id"] = user_id
        if temp_password is not UNSET:
            field_dict["temp_password"] = temp_password
        if roles_assigned is not UNSET:
            field_dict["roles_assigned"] = roles_assigned
        if roles_failed is not UNSET:
            field_dict["roles_failed"] = roles_failed

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        line = d.pop("line", UNSET)

        username = d.pop("username", UNSET)

        _status = d.pop("status", UNSET)
        status: UserImportReportResultsItemStatus | Unset
        if isinstance(_status, Unset):
            status = UNSET
        else:
            status = UserImportReportResultsItemStatus(_status)

        code = d.pop("code", UNSET)

        message = d.pop("message", UNSET)

        user_id = d.pop("user_id", UNSET)

        temp_password = d.pop("temp_password", UNSET)

        roles_assigned = cast(list[str], d.pop("roles_assigned", UNSET))

        roles_failed = cast(list[str], d.pop("roles_failed", UNSET))

        user_import_report_results_item = cls(
            line=line,
            username=username,
            status=status,
            code=code,
            message=message,
            user_id=user_id,
            temp_password=temp_password,
            roles_assigned=roles_assigned,
            roles_failed=roles_failed,
        )

        user_import_report_results_item.additional_properties = d
        return user_import_report_results_item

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
