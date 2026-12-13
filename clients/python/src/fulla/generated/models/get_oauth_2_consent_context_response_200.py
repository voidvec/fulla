from __future__ import annotations

from collections.abc import Mapping
from typing import TYPE_CHECKING, Any, TypeVar, cast

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

if TYPE_CHECKING:
    from ..models.get_oauth_2_consent_context_response_200_org_type_0 import GetOauth2ConsentContextResponse200OrgType0
    from ..models.get_oauth_2_consent_context_response_200_scope_descriptions_item import (
        GetOauth2ConsentContextResponse200ScopeDescriptionsItem,
    )


T = TypeVar("T", bound="GetOauth2ConsentContextResponse200")


@_attrs_define
class GetOauth2ConsentContextResponse200:
    """
    Attributes:
        owner_name (str | Unset): Attribution label: org name for org apps, the creator's display name for personal
            apps; empty for admin-seeded clients and on storage degradation.
        client_name (str | Unset): P1-1: the client's display name (falls back to the client_id).
        logo_uri (str | Unset): P1-1: the client's brand image (absent when unset).
        resources (list[str] | Unset): RFC 8707 (v1.8.0 R2): target resource indicators bound to this consent flow
            (hydrated from par_tx when present).
        scope (str | Unset): Authoritative space-separated scopes when hydrated from par_tx.
        scope_descriptions (list[GetOauth2ConsentContextResponse200ScopeDescriptionsItem] | Unset): P1-1: localized
            descriptions for the scopes named in the `scope` parameter (unknown names omitted; the frontend dictionary is
            the missing-key fallback).
        org (GetOauth2ConsentContextResponse200OrgType0 | None | Unset): The org context this flow is authorizing under
            (design 2.1); null when the flow has no org binding. P1-1 adds the org brand fields (absent when unset).
    """

    owner_name: str | Unset = UNSET
    client_name: str | Unset = UNSET
    logo_uri: str | Unset = UNSET
    resources: list[str] | Unset = UNSET
    scope: str | Unset = UNSET
    scope_descriptions: list[GetOauth2ConsentContextResponse200ScopeDescriptionsItem] | Unset = UNSET
    org: GetOauth2ConsentContextResponse200OrgType0 | None | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        from ..models.get_oauth_2_consent_context_response_200_org_type_0 import (
            GetOauth2ConsentContextResponse200OrgType0,
        )

        owner_name = self.owner_name

        client_name = self.client_name

        logo_uri = self.logo_uri

        resources: list[str] | Unset = UNSET
        if not isinstance(self.resources, Unset):
            resources = self.resources

        scope = self.scope

        scope_descriptions: list[dict[str, Any]] | Unset = UNSET
        if not isinstance(self.scope_descriptions, Unset):
            scope_descriptions = []
            for scope_descriptions_item_data in self.scope_descriptions:
                scope_descriptions_item = scope_descriptions_item_data.to_dict()
                scope_descriptions.append(scope_descriptions_item)

        org: dict[str, Any] | None | Unset
        if isinstance(self.org, Unset):
            org = UNSET
        elif isinstance(self.org, GetOauth2ConsentContextResponse200OrgType0):
            org = self.org.to_dict()
        else:
            org = self.org

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update({})
        if owner_name is not UNSET:
            field_dict["owner_name"] = owner_name
        if client_name is not UNSET:
            field_dict["client_name"] = client_name
        if logo_uri is not UNSET:
            field_dict["logo_uri"] = logo_uri
        if resources is not UNSET:
            field_dict["resources"] = resources
        if scope is not UNSET:
            field_dict["scope"] = scope
        if scope_descriptions is not UNSET:
            field_dict["scope_descriptions"] = scope_descriptions
        if org is not UNSET:
            field_dict["org"] = org

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        from ..models.get_oauth_2_consent_context_response_200_org_type_0 import (
            GetOauth2ConsentContextResponse200OrgType0,
        )
        from ..models.get_oauth_2_consent_context_response_200_scope_descriptions_item import (
            GetOauth2ConsentContextResponse200ScopeDescriptionsItem,
        )

        d = dict(src_dict)
        owner_name = d.pop("owner_name", UNSET)

        client_name = d.pop("client_name", UNSET)

        logo_uri = d.pop("logo_uri", UNSET)

        resources = cast(list[str], d.pop("resources", UNSET))

        scope = d.pop("scope", UNSET)

        _scope_descriptions = d.pop("scope_descriptions", UNSET)
        scope_descriptions: list[GetOauth2ConsentContextResponse200ScopeDescriptionsItem] | Unset = UNSET
        if _scope_descriptions is not UNSET:
            scope_descriptions = []
            for scope_descriptions_item_data in _scope_descriptions:
                scope_descriptions_item = GetOauth2ConsentContextResponse200ScopeDescriptionsItem.from_dict(
                    scope_descriptions_item_data
                )

                scope_descriptions.append(scope_descriptions_item)

        def _parse_org(data: object) -> GetOauth2ConsentContextResponse200OrgType0 | None | Unset:
            if data is None:
                return data
            if isinstance(data, Unset):
                return data
            try:
                if not isinstance(data, dict):
                    raise TypeError()
                org_type_0 = GetOauth2ConsentContextResponse200OrgType0.from_dict(data)

                return org_type_0
            except (TypeError, ValueError, AttributeError, KeyError):
                pass
            return cast(GetOauth2ConsentContextResponse200OrgType0 | None | Unset, data)

        org = _parse_org(d.pop("org", UNSET))

        get_oauth_2_consent_context_response_200 = cls(
            owner_name=owner_name,
            client_name=client_name,
            logo_uri=logo_uri,
            resources=resources,
            scope=scope,
            scope_descriptions=scope_descriptions,
            org=org,
        )

        get_oauth_2_consent_context_response_200.additional_properties = d
        return get_oauth_2_consent_context_response_200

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
