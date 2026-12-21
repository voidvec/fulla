from __future__ import annotations

from collections.abc import Mapping
from typing import TYPE_CHECKING, Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

if TYPE_CHECKING:
    from ..models.get_api_me_applications_scopes_response_200_scopes_item import (
        GetApiMeApplicationsScopesResponse200ScopesItem,
    )


T = TypeVar("T", bound="GetApiMeApplicationsScopesResponse200")


@_attrs_define
class GetApiMeApplicationsScopesResponse200:
    """
    Attributes:
        scopes (list[GetApiMeApplicationsScopesResponse200ScopesItem]):
    """

    scopes: list[GetApiMeApplicationsScopesResponse200ScopesItem]
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        scopes = []
        for scopes_item_data in self.scopes:
            scopes_item = scopes_item_data.to_dict()
            scopes.append(scopes_item)

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "scopes": scopes,
            }
        )

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        from ..models.get_api_me_applications_scopes_response_200_scopes_item import (
            GetApiMeApplicationsScopesResponse200ScopesItem,
        )

        d = dict(src_dict)
        scopes = []
        _scopes = d.pop("scopes")
        for scopes_item_data in _scopes:
            scopes_item = GetApiMeApplicationsScopesResponse200ScopesItem.from_dict(scopes_item_data)

            scopes.append(scopes_item)

        get_api_me_applications_scopes_response_200 = cls(
            scopes=scopes,
        )

        get_api_me_applications_scopes_response_200.additional_properties = d
        return get_api_me_applications_scopes_response_200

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
