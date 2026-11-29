from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar, cast

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="WebhookSubscriptionCreated")


@_attrs_define
class WebhookSubscriptionCreated:
    """P2-2b: created webhook subscription including one-time plaintext signing secret.

    Attributes:
        id (int):
        endpoint_url (str):
        secret_set (bool):
        secret (str): One-time plaintext HMAC-SHA256 signing secret.
        events (list[str]):
        enabled (bool):
        description (str | Unset):
        created_at (str | Unset):
        updated_at (str | Unset):
    """

    id: int
    endpoint_url: str
    secret_set: bool
    secret: str
    events: list[str]
    enabled: bool
    description: str | Unset = UNSET
    created_at: str | Unset = UNSET
    updated_at: str | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        id = self.id

        endpoint_url = self.endpoint_url

        secret_set = self.secret_set

        secret = self.secret

        events = self.events

        enabled = self.enabled

        description = self.description

        created_at = self.created_at

        updated_at = self.updated_at

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "id": id,
                "endpoint_url": endpoint_url,
                "secret_set": secret_set,
                "secret": secret,
                "events": events,
                "enabled": enabled,
            }
        )
        if description is not UNSET:
            field_dict["description"] = description
        if created_at is not UNSET:
            field_dict["created_at"] = created_at
        if updated_at is not UNSET:
            field_dict["updated_at"] = updated_at

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        id = d.pop("id")

        endpoint_url = d.pop("endpoint_url")

        secret_set = d.pop("secret_set")

        secret = d.pop("secret")

        events = cast(list[str], d.pop("events"))

        enabled = d.pop("enabled")

        description = d.pop("description", UNSET)

        created_at = d.pop("created_at", UNSET)

        updated_at = d.pop("updated_at", UNSET)

        webhook_subscription_created = cls(
            id=id,
            endpoint_url=endpoint_url,
            secret_set=secret_set,
            secret=secret,
            events=events,
            enabled=enabled,
            description=description,
            created_at=created_at,
            updated_at=updated_at,
        )

        webhook_subscription_created.additional_properties = d
        return webhook_subscription_created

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
