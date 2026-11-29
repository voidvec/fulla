from __future__ import annotations

from collections.abc import Mapping
from typing import TYPE_CHECKING, Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

if TYPE_CHECKING:
    from ..models.webhook_subscription import WebhookSubscription


T = TypeVar("T", bound="GetApiAdminWebhooksResponse200")


@_attrs_define
class GetApiAdminWebhooksResponse200:
    """
    Attributes:
        status (str | Unset):
        total (int | Unset):
        webhooks (list[WebhookSubscription] | Unset):
    """

    status: str | Unset = UNSET
    total: int | Unset = UNSET
    webhooks: list[WebhookSubscription] | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        status = self.status

        total = self.total

        webhooks: list[dict[str, Any]] | Unset = UNSET
        if not isinstance(self.webhooks, Unset):
            webhooks = []
            for webhooks_item_data in self.webhooks:
                webhooks_item = webhooks_item_data.to_dict()
                webhooks.append(webhooks_item)

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if status is not UNSET:
            field_dict["status"] = status
        if total is not UNSET:
            field_dict["total"] = total
        if webhooks is not UNSET:
            field_dict["webhooks"] = webhooks

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        from ..models.webhook_subscription import WebhookSubscription

        d = dict(src_dict)
        status = d.pop("status", UNSET)

        total = d.pop("total", UNSET)

        _webhooks = d.pop("webhooks", UNSET)
        webhooks: list[WebhookSubscription] | Unset = UNSET
        if _webhooks is not UNSET:
            webhooks = []
            for webhooks_item_data in _webhooks:
                webhooks_item = WebhookSubscription.from_dict(webhooks_item_data)

                webhooks.append(webhooks_item)

        get_api_admin_webhooks_response_200 = cls(
            status=status,
            total=total,
            webhooks=webhooks,
        )

        get_api_admin_webhooks_response_200.additional_properties = d
        return get_api_admin_webhooks_response_200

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
