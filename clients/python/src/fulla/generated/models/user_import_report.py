from __future__ import annotations

from collections.abc import Mapping
from typing import TYPE_CHECKING, Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..models.user_import_report_mode import UserImportReportMode
from ..types import UNSET, Unset

if TYPE_CHECKING:
    from ..models.user_import_report_results_item import UserImportReportResultsItem


T = TypeVar("T", bound="UserImportReport")


@_attrs_define
class UserImportReport:
    """P2-5b: per-row outcome of a user bulk import. temp_password appears only for created rows that supplied no password
    cell (reported once, stored only as a PBKDF2 hash).

        Attributes:
            status (str):
            mode (UserImportReportMode):
            total (int):
            created (int):
            skipped (int):
            failed (int):
            results (list[UserImportReportResultsItem]):
            duration_ms (int | Unset):
            message (str | Unset):
    """

    status: str
    mode: UserImportReportMode
    total: int
    created: int
    skipped: int
    failed: int
    results: list[UserImportReportResultsItem]
    duration_ms: int | Unset = UNSET
    message: str | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        status = self.status

        mode = self.mode.value

        total = self.total

        created = self.created

        skipped = self.skipped

        failed = self.failed

        results = []
        for results_item_data in self.results:
            results_item = results_item_data.to_dict()
            results.append(results_item)

        duration_ms = self.duration_ms

        message = self.message

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "status": status,
                "mode": mode,
                "total": total,
                "created": created,
                "skipped": skipped,
                "failed": failed,
                "results": results,
            }
        )
        if duration_ms is not UNSET:
            field_dict["duration_ms"] = duration_ms
        if message is not UNSET:
            field_dict["message"] = message

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        from ..models.user_import_report_results_item import UserImportReportResultsItem

        d = dict(src_dict)
        status = d.pop("status")

        mode = UserImportReportMode(d.pop("mode"))

        total = d.pop("total")

        created = d.pop("created")

        skipped = d.pop("skipped")

        failed = d.pop("failed")

        results = []
        _results = d.pop("results")
        for results_item_data in _results:
            results_item = UserImportReportResultsItem.from_dict(results_item_data)

            results.append(results_item)

        duration_ms = d.pop("duration_ms", UNSET)

        message = d.pop("message", UNSET)

        user_import_report = cls(
            status=status,
            mode=mode,
            total=total,
            created=created,
            skipped=skipped,
            failed=failed,
            results=results,
            duration_ms=duration_ms,
            message=message,
        )

        user_import_report.additional_properties = d
        return user_import_report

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
