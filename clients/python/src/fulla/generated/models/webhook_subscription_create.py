from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar, cast

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="WebhookSubscriptionCreate")


@_attrs_define
class WebhookSubscriptionCreate:
    """P2-2b: create/update body for webhook subscriptions. On PUT updates, omitted optional fields (events, description,
    enabled) preserve existing stored values; pass events: [] explicitly to subscribe to all events.

        Attributes:
            endpoint_url (str): Must start with https:// (non-private targets unless
                custom_config.webhooks.allow_private_targets is enabled).
            events (list[str] | Unset): Optional event filter from audit_events::kAllEvents; on POST omitted or []
                subscribes to all events; on PUT omitted preserves the current filter.
            description (str | Unset):
            enabled (bool | Unset):
    """

    endpoint_url: str
    events: list[str] | Unset = UNSET
    description: str | Unset = UNSET
    enabled: bool | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        endpoint_url = self.endpoint_url

        events: list[str] | Unset = UNSET
        if not isinstance(self.events, Unset):
            events = self.events

        description = self.description

        enabled = self.enabled

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "endpoint_url": endpoint_url,
            }
        )
        if events is not UNSET:
            field_dict["events"] = events
        if description is not UNSET:
            field_dict["description"] = description
        if enabled is not UNSET:
            field_dict["enabled"] = enabled

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        endpoint_url = d.pop("endpoint_url")

        events = cast(list[str], d.pop("events", UNSET))

        description = d.pop("description", UNSET)

        enabled = d.pop("enabled", UNSET)

        webhook_subscription_create = cls(
            endpoint_url=endpoint_url,
            events=events,
            description=description,
            enabled=enabled,
        )

        webhook_subscription_create.additional_properties = d
        return webhook_subscription_create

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
