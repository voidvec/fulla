from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="UserDataExportResponseAuditEventsItem")


@_attrs_define
class UserDataExportResponseAuditEventsItem:
    """
    Attributes:
        timestamp (str | Unset):
        action (str | Unset):
        outcome (str | Unset):
        target_type (str | Unset):
        target_id (str | Unset):
        ip (str | Unset):
        request_id (str | Unset):
    """

    timestamp: str | Unset = UNSET
    action: str | Unset = UNSET
    outcome: str | Unset = UNSET
    target_type: str | Unset = UNSET
    target_id: str | Unset = UNSET
    ip: str | Unset = UNSET
    request_id: str | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        timestamp = self.timestamp

        action = self.action

        outcome = self.outcome

        target_type = self.target_type

        target_id = self.target_id

        ip = self.ip

        request_id = self.request_id

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if timestamp is not UNSET:
            field_dict["timestamp"] = timestamp
        if action is not UNSET:
            field_dict["action"] = action
        if outcome is not UNSET:
            field_dict["outcome"] = outcome
        if target_type is not UNSET:
            field_dict["target_type"] = target_type
        if target_id is not UNSET:
            field_dict["target_id"] = target_id
        if ip is not UNSET:
            field_dict["ip"] = ip
        if request_id is not UNSET:
            field_dict["request_id"] = request_id

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        timestamp = d.pop("timestamp", UNSET)

        action = d.pop("action", UNSET)

        outcome = d.pop("outcome", UNSET)

        target_type = d.pop("target_type", UNSET)

        target_id = d.pop("target_id", UNSET)

        ip = d.pop("ip", UNSET)

        request_id = d.pop("request_id", UNSET)

        user_data_export_response_audit_events_item = cls(
            timestamp=timestamp,
            action=action,
            outcome=outcome,
            target_type=target_type,
            target_id=target_id,
            ip=ip,
            request_id=request_id,
        )

        user_data_export_response_audit_events_item.additional_properties = d
        return user_data_export_response_audit_events_item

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
