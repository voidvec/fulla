from http import HTTPStatus
from typing import Any
from urllib.parse import quote

import httpx

from ... import errors
from ...client import AuthenticatedClient, Client
from ...types import Response


def _get_kwargs(
    key: str,
    locale: str,
) -> dict[str, Any]:

    _kwargs: dict[str, Any] = {
        "method": "delete",
        "url": "/api/admin/email-templates/{key}/{locale}".format(
            key=quote(str(key), safe=""),
            locale=quote(str(locale), safe=""),
        ),
    }

    return _kwargs


def _parse_response(*, client: AuthenticatedClient | Client, response: httpx.Response) -> Any | None:
    if response.status_code == 200:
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
    key: str,
    locale: str,
    *,
    client: AuthenticatedClient,
) -> Response[Any]:
    """Delete Email Template Override

     #578: delete a template override so the BUILT-IN default takes effect again (rendering already falls
    back when no row exists). Unknown override answers 404 EMAIL_TEMPLATE_NOT_FOUND. Audited as
    email_template_deleted.

    Args:
        key (str):
        locale (str):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any]
    """

    kwargs = _get_kwargs(
        key=key,
        locale=locale,
    )

    response = client.get_httpx_client().request(
        **kwargs,
    )

    return _build_response(client=client, response=response)


async def asyncio_detailed(
    key: str,
    locale: str,
    *,
    client: AuthenticatedClient,
) -> Response[Any]:
    """Delete Email Template Override

     #578: delete a template override so the BUILT-IN default takes effect again (rendering already falls
    back when no row exists). Unknown override answers 404 EMAIL_TEMPLATE_NOT_FOUND. Audited as
    email_template_deleted.

    Args:
        key (str):
        locale (str):

    Raises:
        errors.UnexpectedStatus: If the server returns an undocumented status code and Client.raise_on_unexpected_status is True.
        httpx.TimeoutException: If the request takes longer than Client.timeout.

    Returns:
        Response[Any]
    """

    kwargs = _get_kwargs(
        key=key,
        locale=locale,
    )

    response = await client.get_async_httpx_client().request(**kwargs)

    return _build_response(client=client, response=response)
