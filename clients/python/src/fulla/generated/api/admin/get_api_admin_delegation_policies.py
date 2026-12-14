from http import HTTPStatus
from typing import Any, cast

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.delegation_policy_list_response import DelegationPolicyListResponse
from ...types import UNSET, Response, Unset


def _get_kwargs(
    *,
    actor_client_id: str | Unset = UNSET,
) -> dict[str, Any]:

    params: dict[str, Any] = {}

    params["actor_client_id"] = actor_client_id

    params = {k: v for k, v in params.items() if v is not UNSET and v is not None}

    _kwargs: dict[str, Any] = {
        "method": "get",
        "url": "/api/admin/delegation-policies",
        "params": params,
    }

    return _kwargs


def _parse_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Any | DelegationPolicyListResponse | None:
    if response.status_code == 200:
        response_200 = DelegationPolicyListResponse.from_dict(response.json())

        return response_200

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
) -> Response[Any | DelegationPolicyListResponse]:
    return Response(
        status_code=HTTPStatus(response.status_code),
        content=response.content,
        headers=response.headers,
        parsed=_parse_response(client=client, response=response),
    )


def sync_detailed(
    *,
    client: AuthenticatedClient,
    actor_client_id: str | Unset = UNSET,
) -> Response[Any | DelegationPolicyListResponse]:
    """List Token Exchange delegation policies

     List configured RFC 8693 explicit delegation policies with optional actor_client_id filter.

    Args:
        actor_client_id (str | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | DelegationPolicyListResponse]
    """

    kwargs = _get_kwargs(
        actor_client_id=actor_client_id,
    )

    response = client.get_httpx_client().request(
        **kwargs,
    )

    return _build_response(client=client, response=response)


def sync(
    *,
    client: AuthenticatedClient,
    actor_client_id: str | Unset = UNSET,
) -> Any | DelegationPolicyListResponse | None:
    """List Token Exchange delegation policies

     List configured RFC 8693 explicit delegation policies with optional actor_client_id filter.

    Args:
        actor_client_id (str | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | DelegationPolicyListResponse
    """

    return sync_detailed(
        client=client,
        actor_client_id=actor_client_id,
    ).parsed


async def asyncio_detailed(
    *,
    client: AuthenticatedClient,
    actor_client_id: str | Unset = UNSET,
) -> Response[Any | DelegationPolicyListResponse]:
    """List Token Exchange delegation policies

     List configured RFC 8693 explicit delegation policies with optional actor_client_id filter.

    Args:
        actor_client_id (str | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | DelegationPolicyListResponse]
    """

    kwargs = _get_kwargs(
        actor_client_id=actor_client_id,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)


async def asyncio(
    *,
    client: AuthenticatedClient,
    actor_client_id: str | Unset = UNSET,
) -> Any | DelegationPolicyListResponse | None:
    """List Token Exchange delegation policies

     List configured RFC 8693 explicit delegation policies with optional actor_client_id filter.

    Args:
        actor_client_id (str | Unset):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | DelegationPolicyListResponse
    """

    return (
        await asyncio_detailed(
            client=client,
            actor_client_id=actor_client_id,
        )
    ).parsed
