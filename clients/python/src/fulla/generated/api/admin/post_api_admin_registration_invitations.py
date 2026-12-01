from http import HTTPStatus
from typing import Any, cast

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.post_api_admin_registration_invitations_body import PostApiAdminRegistrationInvitationsBody
from ...models.post_api_admin_registration_invitations_response_201 import (
    PostApiAdminRegistrationInvitationsResponse201,
)
from ...types import UNSET, Response, Unset


def _get_kwargs(
    *,
    body: PostApiAdminRegistrationInvitationsBody | Unset = UNSET,
) -> dict[str, Any]:
    headers: dict[str, Any] = {}

    _kwargs: dict[str, Any] = {
        "method": "post",
        "url": "/api/admin/registration-invitations",
    }

    if not isinstance(body, Unset):
        _kwargs["json"] = body.to_dict()

    headers["Content-Type"] = "application/json"

    _kwargs["headers"] = headers
    return _kwargs


def _parse_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Any | PostApiAdminRegistrationInvitationsResponse201 | None:
    if response.status_code == 201:
        response_201 = PostApiAdminRegistrationInvitationsResponse201.from_dict(response.json())

        return response_201

    if response.status_code == 400:
        response_400 = cast(Any, None)
        return response_400

    if response.status_code == 401:
        response_401 = cast(Any, None)
        return response_401

    if response.status_code == 404:
        response_404 = cast(Any, None)
        return response_404

    if client.raise_on_unexpected_status:
        raise errors.UnexpectedStatus(response.status_code, response.content)
    else:
        return None


def _build_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Response[Any | PostApiAdminRegistrationInvitationsResponse201]:
    return Response(
        status_code=HTTPStatus(response.status_code),
        content=response.content,
        headers=response.headers,
        parsed=_parse_response(client=client, response=response),
    )


def sync_detailed(
    *,
    client: AuthenticatedClient,
    body: PostApiAdminRegistrationInvitationsBody | Unset = UNSET,
) -> Response[Any | PostApiAdminRegistrationInvitationsResponse201]:
    """Create Registration Invitation

     Issue an invitation code for invite-only registration (P2-5c). The raw code is returned ONCE in this
    response (only its SHA-256 hash is stored) and must be delivered out-of-band. Audit:
    registration_invitation_created.

    Args:
        body (PostApiAdminRegistrationInvitationsBody | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | PostApiAdminRegistrationInvitationsResponse201]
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
    body: PostApiAdminRegistrationInvitationsBody | Unset = UNSET,
) -> Any | PostApiAdminRegistrationInvitationsResponse201 | None:
    """Create Registration Invitation

     Issue an invitation code for invite-only registration (P2-5c). The raw code is returned ONCE in this
    response (only its SHA-256 hash is stored) and must be delivered out-of-band. Audit:
    registration_invitation_created.

    Args:
        body (PostApiAdminRegistrationInvitationsBody | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | PostApiAdminRegistrationInvitationsResponse201
    """

    return sync_detailed(
        client=client,
        body=body,
    ).parsed


async def asyncio_detailed(
    *,
    client: AuthenticatedClient,
    body: PostApiAdminRegistrationInvitationsBody | Unset = UNSET,
) -> Response[Any | PostApiAdminRegistrationInvitationsResponse201]:
    """Create Registration Invitation

     Issue an invitation code for invite-only registration (P2-5c). The raw code is returned ONCE in this
    response (only its SHA-256 hash is stored) and must be delivered out-of-band. Audit:
    registration_invitation_created.

    Args:
        body (PostApiAdminRegistrationInvitationsBody | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | PostApiAdminRegistrationInvitationsResponse201]
    """

    kwargs = _get_kwargs(
        body=body,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)


async def asyncio(
    *,
    client: AuthenticatedClient,
    body: PostApiAdminRegistrationInvitationsBody | Unset = UNSET,
) -> Any | PostApiAdminRegistrationInvitationsResponse201 | None:
    """Create Registration Invitation

     Issue an invitation code for invite-only registration (P2-5c). The raw code is returned ONCE in this
    response (only its SHA-256 hash is stored) and must be delivered out-of-band. Audit:
    registration_invitation_created.

    Args:
        body (PostApiAdminRegistrationInvitationsBody | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | PostApiAdminRegistrationInvitationsResponse201
    """

    return (
        await asyncio_detailed(
            client=client,
            body=body,
        )
    ).parsed
