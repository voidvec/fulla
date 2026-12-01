from http import HTTPStatus
from typing import Any

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.get_api_register_info_response_200 import GetApiRegisterInfoResponse200
from ...types import Response


def _get_kwargs() -> dict[str, Any]:

    _kwargs: dict[str, Any] = {
        "method": "get",
        "url": "/api/register/info",
    }

    return _kwargs


def _parse_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> GetApiRegisterInfoResponse200 | None:
    if response.status_code == 200:
        response_200 = GetApiRegisterInfoResponse200.from_dict(response.json())

        return response_200

    if client.raise_on_unexpected_status:
        raise errors.UnexpectedStatus(response.status_code, response.content)
    else:
        return None


def _build_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Response[GetApiRegisterInfoResponse200]:
    return Response(
        status_code=HTTPStatus(response.status_code),
        content=response.content,
        headers=response.headers,
        parsed=_parse_response(client=client, response=response),
    )


def sync_detailed(
    *,
    client: AuthenticatedClient | Client,
) -> Response[GetApiRegisterInfoResponse200]:
    """Registration mode

     Public registration-mode discovery (P2-5c): tells the register form whether this deployment gates
    sign-up behind invitation codes (custom_config.registration.invite_only, default false). Anonymous;
    reads configuration only.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[GetApiRegisterInfoResponse200]
    """

    kwargs = _get_kwargs()

    response = client.get_httpx_client().request(
        **kwargs,
    )

    return _build_response(client=client, response=response)


def sync(
    *,
    client: AuthenticatedClient | Client,
) -> GetApiRegisterInfoResponse200 | None:
    """Registration mode

     Public registration-mode discovery (P2-5c): tells the register form whether this deployment gates
    sign-up behind invitation codes (custom_config.registration.invite_only, default false). Anonymous;
    reads configuration only.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        GetApiRegisterInfoResponse200
    """

    return sync_detailed(
        client=client,
    ).parsed


async def asyncio_detailed(
    *,
    client: AuthenticatedClient | Client,
) -> Response[GetApiRegisterInfoResponse200]:
    """Registration mode

     Public registration-mode discovery (P2-5c): tells the register form whether this deployment gates
    sign-up behind invitation codes (custom_config.registration.invite_only, default false). Anonymous;
    reads configuration only.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[GetApiRegisterInfoResponse200]
    """

    kwargs = _get_kwargs()

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)


async def asyncio(
    *,
    client: AuthenticatedClient | Client,
) -> GetApiRegisterInfoResponse200 | None:
    """Registration mode

     Public registration-mode discovery (P2-5c): tells the register form whether this deployment gates
    sign-up behind invitation codes (custom_config.registration.invite_only, default false). Anonymous;
    reads configuration only.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        GetApiRegisterInfoResponse200
    """

    return (
        await asyncio_detailed(
            client=client,
        )
    ).parsed
