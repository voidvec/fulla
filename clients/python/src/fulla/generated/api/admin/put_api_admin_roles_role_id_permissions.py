from http import HTTPStatus
from typing import Any
from urllib.parse import quote

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.put_api_admin_roles_role_id_permissions_body import PutApiAdminRolesRoleIdPermissionsBody
from ...types import Response


def _get_kwargs(
    role_id: int,
    *,
    body: PutApiAdminRolesRoleIdPermissionsBody,
) -> dict[str, Any]:
    headers: dict[str, Any] = {}

    _kwargs: dict[str, Any] = {
        "method": "put",
        "url": "/api/admin/roles/{role_id}/permissions".format(
            role_id=quote(str(role_id), safe=""),
        ),
    }

    _kwargs["json"] = body.to_dict()

    headers["Content-Type"] = "application/json"

    _kwargs["headers"] = headers
    return _kwargs


def _parse_response(*, client: AuthenticatedClient | Client, response: httpx.Response) -> Any | None:
    if response.status_code == 200:
        return None

    if response.status_code == 400:
        return None

    if response.status_code == 404:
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
    role_id: int,
    *,
    client: AuthenticatedClient,
    body: PutApiAdminRolesRoleIdPermissionsBody,
) -> Response[Any]:
    """Replace Role Permissions

     P1-8 (#285): FULL-REPLACE the role's permission set. Every listed name must exist in the permissions
    catalog; unknown names fail the whole replace. An empty permissions array clears the role's
    permissions (#572). The body must be a JSON object with a permissions member; anything else is a
    400. Audited as role_permissions_updated; the role-permission cache entry is invalidated on commit.

    Args:
        role_id (int):
        body (PutApiAdminRolesRoleIdPermissionsBody):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any]
    """

    kwargs = _get_kwargs(
        role_id=role_id,
        body=body,
    )

    response = client.get_httpx_client().request(
        **kwargs,
    )

    return _build_response(client=client, response=response)


async def asyncio_detailed(
    role_id: int,
    *,
    client: AuthenticatedClient,
    body: PutApiAdminRolesRoleIdPermissionsBody,
) -> Response[Any]:
    """Replace Role Permissions

     P1-8 (#285): FULL-REPLACE the role's permission set. Every listed name must exist in the permissions
    catalog; unknown names fail the whole replace. An empty permissions array clears the role's
    permissions (#572). The body must be a JSON object with a permissions member; anything else is a
    400. Audited as role_permissions_updated; the role-permission cache entry is invalidated on commit.

    Args:
        role_id (int):
        body (PutApiAdminRolesRoleIdPermissionsBody):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any]
    """

    kwargs = _get_kwargs(
        role_id=role_id,
        body=body,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)
