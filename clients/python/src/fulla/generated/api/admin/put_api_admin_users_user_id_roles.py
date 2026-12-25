from http import HTTPStatus
from typing import Any
from urllib.parse import quote

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.put_api_admin_users_user_id_roles_body import PutApiAdminUsersUserIdRolesBody
from ...types import UNSET, Response, Unset


def _get_kwargs(
    user_id: int,
    *,
    body: PutApiAdminUsersUserIdRolesBody | Unset = UNSET,
) -> dict[str, Any]:
    headers: dict[str, Any] = {}

    _kwargs: dict[str, Any] = {
        "method": "put",
        "url": "/api/admin/users/{user_id}/roles".format(
            user_id=quote(str(user_id), safe=""),
        ),
    }

    if not isinstance(body, Unset):
        _kwargs["json"] = body.to_dict()

    headers["Content-Type"] = "application/json"

    _kwargs["headers"] = headers
    return _kwargs


def _parse_response(*, client: AuthenticatedClient | Client, response: httpx.Response) -> Any | None:
    if response.status_code == 200:
        return None

    if response.status_code == 400:
        return None

    if response.status_code == 409:
        return None

    if client.raise_on_unexpected_status:
        raise errors.UnexpectedStatus(response.status_code, response.content)
    else:
        return None


def _build_response(*, client: AuthenticatedClient | Client, response: httpx.Response) -> Response[Any]:
    return Response(
        status_code=HTTPStatus(response.status_code),
        content=response.content,
        headers=response.headers,
        parsed=_parse_response(client=client, response=response),
    )


def sync_detailed(
    user_id: int,
    *,
    client: AuthenticatedClient,
    body: PutApiAdminUsersUserIdRolesBody | Unset = UNSET,
) -> Response[Any]:
    """Assign User Roles

     Assign roles to a specific user. Every requested role name must exist — one unknown (or non-string)
    entry fails the WHOLE replace with 400 naming the first unknown role; nothing is written (no partial
    grants).

    Args:
        user_id (int):
        body (PutApiAdminUsersUserIdRolesBody | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any]
    """

    kwargs = _get_kwargs(
        user_id=user_id,
        body=body,
    )

    response = client.get_httpx_client().request(
        **kwargs,
    )

    return _build_response(client=client, response=response)


async def asyncio_detailed(
    user_id: int,
    *,
    client: AuthenticatedClient,
    body: PutApiAdminUsersUserIdRolesBody | Unset = UNSET,
) -> Response[Any]:
    """Assign User Roles

     Assign roles to a specific user. Every requested role name must exist — one unknown (or non-string)
    entry fails the WHOLE replace with 400 naming the first unknown role; nothing is written (no partial
    grants).

    Args:
        user_id (int):
        body (PutApiAdminUsersUserIdRolesBody | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any]
    """

    kwargs = _get_kwargs(
        user_id=user_id,
        body=body,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)
