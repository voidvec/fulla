from http import HTTPStatus
from typing import Any, cast
from urllib.parse import quote

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...models.webhook_subscription import WebhookSubscription
from ...models.webhook_subscription_create import WebhookSubscriptionCreate
from ...types import Response


def _get_kwargs(
    webhook_id: str,
    *,
    body: WebhookSubscriptionCreate,
) -> dict[str, Any]:
    headers: dict[str, Any] = {}

    _kwargs: dict[str, Any] = {
        "method": "put",
        "url": "/api/admin/webhooks/{webhook_id}".format(
            webhook_id=quote(str(webhook_id), safe=""),
        ),
    }

    _kwargs["json"] = body.to_dict()

    headers["Content-Type"] = "application/json"

    _kwargs["headers"] = headers
    return _kwargs


def _parse_response(
    *, client: AuthenticatedClient | Client, response: httpx.Response
) -> Any | WebhookSubscription | None:
    if response.status_code == 200:
        response_200 = WebhookSubscription.from_dict(response.json())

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
) -> Response[Any | WebhookSubscription]:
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
    body: WebhookSubscriptionCreate,
) -> Response[Any | WebhookSubscription]:
    """Update Webhook Subscription

     P2-2b: update endpoint_url and optionally events filter, description, and enabled state. Omitted
    optional fields preserve existing values. Requires `webhooks:write` or `admin`.

    Args:
        webhook_id (str):
        body (WebhookSubscriptionCreate): P2-2b: create/update body for webhook subscriptions. On
            PUT updates, omitted optional fields (events, description, enabled) preserve existing
            stored values; pass events: [] explicitly to subscribe to all events.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | WebhookSubscription]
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
    body: WebhookSubscriptionCreate,
) -> Any | WebhookSubscription | None:
    """Update Webhook Subscription

     P2-2b: update endpoint_url and optionally events filter, description, and enabled state. Omitted
    optional fields preserve existing values. Requires `webhooks:write` or `admin`.

    Args:
        webhook_id (str):
        body (WebhookSubscriptionCreate): P2-2b: create/update body for webhook subscriptions. On
            PUT updates, omitted optional fields (events, description, enabled) preserve existing
            stored values; pass events: [] explicitly to subscribe to all events.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | WebhookSubscription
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
    body: WebhookSubscriptionCreate,
) -> Response[Any | WebhookSubscription]:
    """Update Webhook Subscription

     P2-2b: update endpoint_url and optionally events filter, description, and enabled state. Omitted
    optional fields preserve existing values. Requires `webhooks:write` or `admin`.

    Args:
        webhook_id (str):
        body (WebhookSubscriptionCreate): P2-2b: create/update body for webhook subscriptions. On
            PUT updates, omitted optional fields (events, description, enabled) preserve existing
            stored values; pass events: [] explicitly to subscribe to all events.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any | WebhookSubscription]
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
    body: WebhookSubscriptionCreate,
) -> Any | WebhookSubscription | None:
    """Update Webhook Subscription

     P2-2b: update endpoint_url and optionally events filter, description, and enabled state. Omitted
    optional fields preserve existing values. Requires `webhooks:write` or `admin`.

    Args:
        webhook_id (str):
        body (WebhookSubscriptionCreate): P2-2b: create/update body for webhook subscriptions. On
            PUT updates, omitted optional fields (events, description, enabled) preserve existing
            stored values; pass events: [] explicitly to subscribe to all events.

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Any | WebhookSubscription
    """

    return (
        await asyncio_detailed(
            webhook_id=webhook_id,
            client=client,
            body=body,
        )
    ).parsed
