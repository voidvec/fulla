from http import HTTPStatus
from typing import Any, cast

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.user_import_report import UserImportReport
from ...models.user_import_request import UserImportRequest
from ...types import Response


def _get_kwargs(
    *,
    body: UserImportRequest,
) -> dict[str, Any]:
    headers: dict[str, Any] = {}

    _kwargs: dict[str, Any] = {
        "method": "post",
        "url": "/api/admin/users/import",
    }

    _kwargs["json"] = body.to_dict()

    headers["Content-Type"] = "application/json"

    _kwargs["headers"] = headers
    return _kwargs


def _parse_response(*, client: AuthenticatedClient | Client, response: httpx.Response) -> Any | UserImportReport | None:
    if response.status_code == 200:
        response_200 = UserImportReport.from_dict(response.json())

        return response_200

    if response.status_code == 400:
        response_400 = cast(Any, None)
        return response_400

    if response.status_code == 401:
        response_401 = cast(Any, None)
        return response_401

    if response.status_code == 403:
        response_403 = cast(Any, None)
        return response_403

    if client.raise_on_unexpected_status:
        raise errors.UnexpectedStatus(response.status_code, response.content)
    else:
        return None


def _build_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Response[Any | UserImportReport]:
    return Response(
        status_code=HTTPStatus(response.status_code),
        content=response.content,
        headers=response.headers,
        parsed=_parse_response(client=client, response=response),
    )


def sync_detailed(
    *,
    client: AuthenticatedClient,
    body: UserImportRequest,
) -> Response[Any | UserImportReport]:
    """Import Users

     Bulk-create users from a CSV document (P2-5b). Rows follow the same rules as single create: username
    1-100 chars of [A-Za-z0-9_], password at least auth.min_password_length (when present), RFC 5321
    email, roles must exist. skipped = username or email already exists, so re-running the same file
    never duplicates anybody. Rows without a password get a generated temporary password (temp_password,
    reported once) that must be changed at first sign-in. Caps: 2 MiB and 2000 data rows per request.
    Audit: user_create per created user plus one user_import_completed summary (counts only, never an
    address).

    Args:
        body (UserImportRequest): P2-5b: CSV bulk user import request. The csv field carries an
            RFC 4180 document (header row + data rows; username required, email / password /
            must_change_password / roles optional). Caps: 2 MiB and 2000 data rows per request.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | UserImportReport]
    """

    kwargs = _get_kwargs(
        body=body,
    )

    response = client.get_httpx_client().request(
        **kwargs,
    )

    return _build_response(client=client, response=response)


def sync(
    *,
    client: AuthenticatedClient,
    body: UserImportRequest,
) -> Any | UserImportReport | None:
    """Import Users

     Bulk-create users from a CSV document (P2-5b). Rows follow the same rules as single create: username
    1-100 chars of [A-Za-z0-9_], password at least auth.min_password_length (when present), RFC 5321
    email, roles must exist. skipped = username or email already exists, so re-running the same file
    never duplicates anybody. Rows without a password get a generated temporary password (temp_password,
    reported once) that must be changed at first sign-in. Caps: 2 MiB and 2000 data rows per request.
    Audit: user_create per created user plus one user_import_completed summary (counts only, never an
    address).

    Args:
        body (UserImportRequest): P2-5b: CSV bulk user import request. The csv field carries an
            RFC 4180 document (header row + data rows; username required, email / password /
            must_change_password / roles optional). Caps: 2 MiB and 2000 data rows per request.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | UserImportReport
    """

    return sync_detailed(
        client=client,
        body=body,
    ).parsed


async def asyncio_detailed(
    *,
    client: AuthenticatedClient,
    body: UserImportRequest,
) -> Response[Any | UserImportReport]:
    """Import Users

     Bulk-create users from a CSV document (P2-5b). Rows follow the same rules as single create: username
    1-100 chars of [A-Za-z0-9_], password at least auth.min_password_length (when present), RFC 5321
    email, roles must exist. skipped = username or email already exists, so re-running the same file
    never duplicates anybody. Rows without a password get a generated temporary password (temp_password,
    reported once) that must be changed at first sign-in. Caps: 2 MiB and 2000 data rows per request.
    Audit: user_create per created user plus one user_import_completed summary (counts only, never an
    address).

    Args:
        body (UserImportRequest): P2-5b: CSV bulk user import request. The csv field carries an
            RFC 4180 document (header row + data rows; username required, email / password /
            must_change_password / roles optional). Caps: 2 MiB and 2000 data rows per request.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | UserImportReport]
    """

    kwargs = _get_kwargs(
        body=body,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)


async def asyncio(
    *,
    client: AuthenticatedClient,
    body: UserImportRequest,
) -> Any | UserImportReport | None:
    """Import Users

     Bulk-create users from a CSV document (P2-5b). Rows follow the same rules as single create: username
    1-100 chars of [A-Za-z0-9_], password at least auth.min_password_length (when present), RFC 5321
    email, roles must exist. skipped = username or email already exists, so re-running the same file
    never duplicates anybody. Rows without a password get a generated temporary password (temp_password,
    reported once) that must be changed at first sign-in. Caps: 2 MiB and 2000 data rows per request.
    Audit: user_create per created user plus one user_import_completed summary (counts only, never an
    address).

    Args:
        body (UserImportRequest): P2-5b: CSV bulk user import request. The csv field carries an
            RFC 4180 document (header row + data rows; username required, email / password /
            must_change_password / roles optional). Caps: 2 MiB and 2000 data rows per request.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | UserImportReport
    """

    return (
        await asyncio_detailed(
            client=client,
            body=body,
        )
    ).parsed
