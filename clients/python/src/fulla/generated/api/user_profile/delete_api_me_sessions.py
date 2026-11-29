from http import HTTPStatus
from typing import Any

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.error_envelope import ErrorEnvelope
from ...models.revoke_all_sessions_response import RevokeAllSessionsResponse
from ...types import UNSET, Response, Unset


def _get_kwargs(
    *,
    exclude_current: bool | Unset = UNSET,
) -> dict[str, Any]:

    params: dict[str, Any] = {}

    params["exclude_current"] = exclude_current

    params = {k: v for k, v in params.items() if v is not UNSET and v is not None}

    _kwargs: dict[str, Any] = {
        "method": "delete",
        "url": "/api/me/sessions",
        "params": params,
    }

    return _kwargs


def _parse_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> ErrorEnvelope | RevokeAllSessionsResponse | None:
    if response.status_code == 200:
        response_200 = RevokeAllSessionsResponse.from_dict(response.json())

        return response_200

    if response.status_code == 401:
        response_401 = ErrorEnvelope.from_dict(response.json())

        return response_401

    if response.status_code == 500:
        response_500 = ErrorEnvelope.from_dict(response.json())

        return response_500

    if client.raise_on_unexpected_status:
        raise errors.UnexpectedStatus(response.status_code, response.content)
    else:
        return None


def _build_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Response[ErrorEnvelope | RevokeAllSessionsResponse]:
    return Response(
        status_code=HTTPStatus(response.status_code),
        content=response.content,
        headers=response.headers,
        parsed=_parse_response(client=client, response=response),
    )


def sync_detailed(
    *,
    client: AuthenticatedClient,
    exclude_current: bool | Unset = UNSET,
) -> Response[ErrorEnvelope | RevokeAllSessionsResponse]:
    """Revoke All Sessions

     Terminate all browser SSO sessions for the current user, optionally keeping the current session.

    Args:
        exclude_current (bool | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[ErrorEnvelope | RevokeAllSessionsResponse]
    """

    kwargs = _get_kwargs(
        exclude_current=exclude_current,
    )

    response = client.get_httpx_client().request(
        **kwargs,
    )

    return _build_response(client=client, response=response)


def sync(
    *,
    client: AuthenticatedClient,
    exclude_current: bool | Unset = UNSET,
) -> ErrorEnvelope | RevokeAllSessionsResponse | None:
    """Revoke All Sessions

     Terminate all browser SSO sessions for the current user, optionally keeping the current session.

    Args:
        exclude_current (bool | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        ErrorEnvelope | RevokeAllSessionsResponse
    """

    return sync_detailed(
        client=client,
        exclude_current=exclude_current,
    ).parsed


async def asyncio_detailed(
    *,
    client: AuthenticatedClient,
    exclude_current: bool | Unset = UNSET,
) -> Response[ErrorEnvelope | RevokeAllSessionsResponse]:
    """Revoke All Sessions

     Terminate all browser SSO sessions for the current user, optionally keeping the current session.

    Args:
        exclude_current (bool | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[ErrorEnvelope | RevokeAllSessionsResponse]
    """

    kwargs = _get_kwargs(
        exclude_current=exclude_current,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)


async def asyncio(
    *,
    client: AuthenticatedClient,
    exclude_current: bool | Unset = UNSET,
) -> ErrorEnvelope | RevokeAllSessionsResponse | None:
    """Revoke All Sessions

     Terminate all browser SSO sessions for the current user, optionally keeping the current session.

    Args:
        exclude_current (bool | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        ErrorEnvelope | RevokeAllSessionsResponse
    """

    return (
        await asyncio_detailed(
            client=client,
            exclude_current=exclude_current,
        )
    ).parsed
