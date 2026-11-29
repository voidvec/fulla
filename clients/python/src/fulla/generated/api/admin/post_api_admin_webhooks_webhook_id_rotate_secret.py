from http import HTTPStatus
from typing import Any, cast
from urllib.parse import quote

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.post_api_admin_webhooks_webhook_id_rotate_secret_body import (
    PostApiAdminWebhooksWebhookIdRotateSecretBody,
)
from ...models.webhook_secret_rotate_response import WebhookSecretRotateResponse
from ...types import UNSET, Response, Unset


def _get_kwargs(
    webhook_id: str,
    *,
    body: PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset = UNSET,
) -> dict[str, Any]:
    headers: dict[str, Any] = {}

    _kwargs: dict[str, Any] = {
        "method": "post",
        "url": "/api/admin/webhooks/{webhook_id}/rotate-secret".format(
            webhook_id=quote(str(webhook_id), safe=""),
        ),
    }

    if not isinstance(body, Unset):
        _kwargs["json"] = body.to_dict()

    headers["Content-Type"] = "application/json"

    _kwargs["headers"] = headers
    return _kwargs


def _parse_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Any | WebhookSecretRotateResponse | None:
    if response.status_code == 200:
        response_200 = WebhookSecretRotateResponse.from_dict(response.json())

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

    if response.status_code == 404:
        response_404 = cast(Any, None)
        return response_404

    if client.raise_on_unexpected_status:
        raise errors.UnexpectedStatus(response.status_code, response.content)
    else:
        return None


def _build_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Response[Any | WebhookSecretRotateResponse]:
    return Response(
        status_code=HTTPStatus(response.status_code),
        content=response.content,
        headers=response.headers,
        parsed=_parse_response(client=client, response=response),
    )


def sync_detailed(
    webhook_id: str,
    *,
    client: AuthenticatedClient,
    body: PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset = UNSET,
) -> Response[Any | WebhookSecretRotateResponse]:
    """Rotate Webhook Secret

     P2-2b: rotate the HMAC-SHA256 signing secret for a webhook subscription; new secret is returned
    once. Requires `webhooks:write` or `admin`.

    Args:
        webhook_id (str):
        body (PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset): Optional empty body (action-
            style operation).

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | WebhookSecretRotateResponse]
    """

    kwargs = _get_kwargs(
        webhook_id=webhook_id,
        body=body,
    )

    response = client.get_httpx_client().request(
        **kwargs,
    )

    return _build_response(client=client, response=response)


def sync(
    webhook_id: str,
    *,
    client: AuthenticatedClient,
    body: PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset = UNSET,
) -> Any | WebhookSecretRotateResponse | None:
    """Rotate Webhook Secret

     P2-2b: rotate the HMAC-SHA256 signing secret for a webhook subscription; new secret is returned
    once. Requires `webhooks:write` or `admin`.

    Args:
        webhook_id (str):
        body (PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset): Optional empty body (action-
            style operation).

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | WebhookSecretRotateResponse
    """

    return sync_detailed(
        webhook_id=webhook_id,
        client=client,
        body=body,
    ).parsed


async def asyncio_detailed(
    webhook_id: str,
    *,
    client: AuthenticatedClient,
    body: PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset = UNSET,
) -> Response[Any | WebhookSecretRotateResponse]:
    """Rotate Webhook Secret

     P2-2b: rotate the HMAC-SHA256 signing secret for a webhook subscription; new secret is returned
    once. Requires `webhooks:write` or `admin`.

    Args:
        webhook_id (str):
        body (PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset): Optional empty body (action-
            style operation).

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | WebhookSecretRotateResponse]
    """

    kwargs = _get_kwargs(
        webhook_id=webhook_id,
        body=body,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)


async def asyncio(
    webhook_id: str,
    *,
    client: AuthenticatedClient,
    body: PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset = UNSET,
) -> Any | WebhookSecretRotateResponse | None:
    """Rotate Webhook Secret

     P2-2b: rotate the HMAC-SHA256 signing secret for a webhook subscription; new secret is returned
    once. Requires `webhooks:write` or `admin`.

    Args:
        webhook_id (str):
        body (PostApiAdminWebhooksWebhookIdRotateSecretBody | Unset): Optional empty body (action-
            style operation).

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | WebhookSecretRotateResponse
    """

    return (
        await asyncio_detailed(
            webhook_id=webhook_id,
            client=client,
            body=body,
        )
    ).parsed
