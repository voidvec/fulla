from http import HTTPStatus
from typing import Any

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.o_auth_2_error import OAuth2Error
from ...models.pushed_authorization_request import PushedAuthorizationRequest
from ...models.pushed_authorization_response import PushedAuthorizationResponse
from ...types import Response


def _get_kwargs(
    *,
    body: PushedAuthorizationRequest,
) -> dict[str, Any]:
    headers: dict[str, Any] = {}

    _kwargs: dict[str, Any] = {
        "method": "post",
        "url": "/oauth2/par",
    }

    _kwargs["data"] = body.to_dict()
    headers["Content-Type"] = "application/x-www-form-urlencoded"

    _kwargs["headers"] = headers
    return _kwargs


def _parse_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> OAuth2Error | PushedAuthorizationResponse | None:
    if response.status_code == 201:
        response_201 = PushedAuthorizationResponse.from_dict(response.json())

        return response_201

    if response.status_code == 400:
        response_400 = OAuth2Error.from_dict(response.json())

        return response_400

    if response.status_code == 401:
        response_401 = OAuth2Error.from_dict(response.json())

        return response_401

    if client.raise_on_unexpected_status:
        raise errors.UnexpectedStatus(response.status_code, response.content)
    else:
        return None


def _build_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Response[OAuth2Error | PushedAuthorizationResponse]:
    return Response(
        status_code=HTTPStatus(response.status_code),
        content=response.content,
        headers=response.headers,
        parsed=_parse_response(client=client, response=response),
    )


def sync_detailed(
    *,
    client: AuthenticatedClient | Client,
    body: PushedAuthorizationRequest,
) -> Response[OAuth2Error | PushedAuthorizationResponse]:
    """Pushed Authorization Request (PAR)

     RFC 9126 Pushed Authorization Request (PAR) endpoint. Authenticates the client via its registered
    token_endpoint_auth_method (client_secret_basic, client_secret_post, private_key_jwt, or none for
    PUBLIC clients), validates the authorization parameters, and returns a short-lived single-use
    request_uri for use at /oauth2/authorize.

    Args:
        body (PushedAuthorizationRequest): RFC 9126 Pushed Authorization Request (form-encoded).
            Authenticates the client (HTTP Basic, client_secret_post, private_key_jwt, or none for
            PUBLIC clients) and registers authorization request parameters.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[OAuth2Error | PushedAuthorizationResponse]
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
    client: AuthenticatedClient | Client,
    body: PushedAuthorizationRequest,
) -> OAuth2Error | PushedAuthorizationResponse | None:
    """Pushed Authorization Request (PAR)

     RFC 9126 Pushed Authorization Request (PAR) endpoint. Authenticates the client via its registered
    token_endpoint_auth_method (client_secret_basic, client_secret_post, private_key_jwt, or none for
    PUBLIC clients), validates the authorization parameters, and returns a short-lived single-use
    request_uri for use at /oauth2/authorize.

    Args:
        body (PushedAuthorizationRequest): RFC 9126 Pushed Authorization Request (form-encoded).
            Authenticates the client (HTTP Basic, client_secret_post, private_key_jwt, or none for
            PUBLIC clients) and registers authorization request parameters.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        OAuth2Error | PushedAuthorizationResponse
    """

    return sync_detailed(
        client=client,
        body=body,
    ).parsed


async def asyncio_detailed(
    *,
    client: AuthenticatedClient | Client,
    body: PushedAuthorizationRequest,
) -> Response[OAuth2Error | PushedAuthorizationResponse]:
    """Pushed Authorization Request (PAR)

     RFC 9126 Pushed Authorization Request (PAR) endpoint. Authenticates the client via its registered
    token_endpoint_auth_method (client_secret_basic, client_secret_post, private_key_jwt, or none for
    PUBLIC clients), validates the authorization parameters, and returns a short-lived single-use
    request_uri for use at /oauth2/authorize.

    Args:
        body (PushedAuthorizationRequest): RFC 9126 Pushed Authorization Request (form-encoded).
            Authenticates the client (HTTP Basic, client_secret_post, private_key_jwt, or none for
            PUBLIC clients) and registers authorization request parameters.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[OAuth2Error | PushedAuthorizationResponse]
    """

    kwargs = _get_kwargs(
        body=body,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)


async def asyncio(
    *,
    client: AuthenticatedClient | Client,
    body: PushedAuthorizationRequest,
) -> OAuth2Error | PushedAuthorizationResponse | None:
    """Pushed Authorization Request (PAR)

     RFC 9126 Pushed Authorization Request (PAR) endpoint. Authenticates the client via its registered
    token_endpoint_auth_method (client_secret_basic, client_secret_post, private_key_jwt, or none for
    PUBLIC clients), validates the authorization parameters, and returns a short-lived single-use
    request_uri for use at /oauth2/authorize.

    Args:
        body (PushedAuthorizationRequest): RFC 9126 Pushed Authorization Request (form-encoded).
            Authenticates the client (HTTP Basic, client_secret_post, private_key_jwt, or none for
            PUBLIC clients) and registers authorization request parameters.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        OAuth2Error | PushedAuthorizationResponse
    """

    return (
        await asyncio_detailed(
            client=client,
            body=body,
        )
    ).parsed
