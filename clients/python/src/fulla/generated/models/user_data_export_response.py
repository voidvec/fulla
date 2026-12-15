from __future__ import annotations

import datetime
from collections.abc import Mapping
from typing import TYPE_CHECKING, Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

if TYPE_CHECKING:
    from ..models.user_data_export_response_audit_events_item import UserDataExportResponseAuditEventsItem
    from ..models.user_data_export_response_authorized_apps_item import UserDataExportResponseAuthorizedAppsItem
    from ..models.user_data_export_response_custom_attributes import UserDataExportResponseCustomAttributes
    from ..models.user_data_export_response_organizations_item import UserDataExportResponseOrganizationsItem
    from ..models.user_data_export_response_profile import UserDataExportResponseProfile
    from ..models.user_data_export_response_sessions_item import UserDataExportResponseSessionsItem


T = TypeVar("T", bound="UserDataExportResponse")


@_attrs_define
class UserDataExportResponse:
    """P3-8 C1 (GDPR Art. 20) self-service personal data export document.

    Attributes:
        schema_version (str):  Example: 1.0.
        exported_at (datetime.datetime):
        profile (UserDataExportResponseProfile):
        custom_attributes (UserDataExportResponseCustomAttributes):
        authorized_apps (list[UserDataExportResponseAuthorizedAppsItem]):
        sessions (list[UserDataExportResponseSessionsItem]):
        organizations (list[UserDataExportResponseOrganizationsItem]):
        audit_events (list[UserDataExportResponseAuditEventsItem]):
    """

    schema_version: str
    exported_at: datetime.datetime
    profile: UserDataExportResponseProfile
    custom_attributes: UserDataExportResponseCustomAttributes
    authorized_apps: list[UserDataExportResponseAuthorizedAppsItem]
    sessions: list[UserDataExportResponseSessionsItem]
    organizations: list[UserDataExportResponseOrganizationsItem]
    audit_events: list[UserDataExportResponseAuditEventsItem]
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        schema_version = self.schema_version

        exported_at = self.exported_at.isoformat()

        profile = self.profile.to_dict()

        custom_attributes = self.custom_attributes.to_dict()

        authorized_apps = []
        for authorized_apps_item_data in self.authorized_apps:
            authorized_apps_item = authorized_apps_item_data.to_dict()
            authorized_apps.append(authorized_apps_item)

        sessions = []
        for sessions_item_data in self.sessions:
            sessions_item = sessions_item_data.to_dict()
            sessions.append(sessions_item)

        organizations = []
        for organizations_item_data in self.organizations:
            organizations_item = organizations_item_data.to_dict()
            organizations.append(organizations_item)

        audit_events = []
        for audit_events_item_data in self.audit_events:
            audit_events_item = audit_events_item_data.to_dict()
            audit_events.append(audit_events_item)

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "schema_version": schema_version,
                "exported_at": exported_at,
                "profile": profile,
                "custom_attributes": custom_attributes,
                "authorized_apps": authorized_apps,
                "sessions": sessions,
                "organizations": organizations,
                "audit_events": audit_events,
            }
        )

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        from ..models.user_data_export_response_audit_events_item import UserDataExportResponseAuditEventsItem
        from ..models.user_data_export_response_authorized_apps_item import UserDataExportResponseAuthorizedAppsItem
        from ..models.user_data_export_response_custom_attributes import UserDataExportResponseCustomAttributes
        from ..models.user_data_export_response_organizations_item import UserDataExportResponseOrganizationsItem
        from ..models.user_data_export_response_profile import UserDataExportResponseProfile
        from ..models.user_data_export_response_sessions_item import UserDataExportResponseSessionsItem

        d = dict(src_dict)
        schema_version = d.pop("schema_version")

        exported_at = datetime.datetime.fromisoformat(d.pop("exported_at"))

        profile = UserDataExportResponseProfile.from_dict(d.pop("profile"))

        custom_attributes = UserDataExportResponseCustomAttributes.from_dict(d.pop("custom_attributes"))

        authorized_apps = []
        _authorized_apps = d.pop("authorized_apps")
        for authorized_apps_item_data in _authorized_apps:
            authorized_apps_item = UserDataExportResponseAuthorizedAppsItem.from_dict(authorized_apps_item_data)

            authorized_apps.append(authorized_apps_item)

        sessions = []
        _sessions = d.pop("sessions")
        for sessions_item_data in _sessions:
            sessions_item = UserDataExportResponseSessionsItem.from_dict(sessions_item_data)

            sessions.append(sessions_item)

        organizations = []
        _organizations = d.pop("organizations")
        for organizations_item_data in _organizations:
            organizations_item = UserDataExportResponseOrganizationsItem.from_dict(organizations_item_data)

            organizations.append(organizations_item)

        audit_events = []
        _audit_events = d.pop("audit_events")
        for audit_events_item_data in _audit_events:
            audit_events_item = UserDataExportResponseAuditEventsItem.from_dict(audit_events_item_data)

            audit_events.append(audit_events_item)

        user_data_export_response = cls(
            schema_version=schema_version,
            exported_at=exported_at,
            profile=profile,
            custom_attributes=custom_attributes,
            authorized_apps=authorized_apps,
            sessions=sessions,
            organizations=organizations,
            audit_events=audit_events,
        )

        user_data_export_response.additional_properties = d
        return user_data_export_response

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
