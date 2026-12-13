from __future__ import annotations

from collections.abc import Mapping
from typing import Any, TypeVar

from attrs import define as _attrs_define
from attrs import field as _attrs_field

from ..types import UNSET, Unset

T = TypeVar("T", bound="PushedAuthorizationRequest")


@_attrs_define
class PushedAuthorizationRequest:
    """RFC 9126 Pushed Authorization Request (form-encoded). Authenticates the client (HTTP Basic, client_secret_post,
    private_key_jwt, or none for PUBLIC clients) and registers authorization request parameters.

        Attributes:
            response_type (str): Response type, must be 'code'.
            redirect_uri (str): Registered redirect URI.
            client_id (str | Unset): Client identifier (may be omitted when using HTTP Basic or private_key_jwt).
            client_secret (str | Unset): Client secret for client_secret_post clients.
            client_assertion_type (str | Unset): RFC 7523 client assertion type (urn:ietf:params:oauth:client-assertion-
                type:jwt-bearer).
            client_assertion (str | Unset): RFC 7523 signed JWT client assertion (RS256 or ES256).
            scope (str | Unset): Space-separated requested scopes.
            state (str | Unset): Opaque CSRF state value (8-512 chars).
            code_challenge (str | Unset): PKCE code challenge (S256).
            code_challenge_method (str | Unset): PKCE code challenge method (must be S256).
            resource (str | Unset): RFC 8707 §2 target resource indicator (absolute URI without fragment; repeatable up to 8
                times in the form body; rejected if passed in query string).
            nonce (str | Unset): OIDC nonce.
            prompt (str | Unset): Space-separated prompt values (none, login, consent).
            max_age (str | Unset): Maximum authentication age in seconds.
            org_id (str | Unset): Optional organization context hint.
    """

    response_type: str
    redirect_uri: str
    client_id: str | Unset = UNSET
    client_secret: str | Unset = UNSET
    client_assertion_type: str | Unset = UNSET
    client_assertion: str | Unset = UNSET
    scope: str | Unset = UNSET
    state: str | Unset = UNSET
    code_challenge: str | Unset = UNSET
    code_challenge_method: str | Unset = UNSET
    resource: str | Unset = UNSET
    nonce: str | Unset = UNSET
    prompt: str | Unset = UNSET
    max_age: str | Unset = UNSET
    org_id: str | Unset = UNSET
    additional_properties: dict[str, Any] = _attrs_field(init=False, factory=dict)

    def to_dict(self) -> dict[str, Any]:
        response_type = self.response_type

        redirect_uri = self.redirect_uri

        client_id = self.client_id

        client_secret = self.client_secret

        client_assertion_type = self.client_assertion_type

        client_assertion = self.client_assertion

        scope = self.scope

        state = self.state

        code_challenge = self.code_challenge

        code_challenge_method = self.code_challenge_method

        resource = self.resource

        nonce = self.nonce

        prompt = self.prompt

        max_age = self.max_age

        org_id = self.org_id

        field_dict: dict[str, Any] = {}
        field_dict.update(self.additional_properties)
        field_dict.update(
            {
                "response_type": response_type,
                "redirect_uri": redirect_uri,
            }
        )
        if client_id is not UNSET:
            field_dict["client_id"] = client_id
        if client_secret is not UNSET:
            field_dict["client_secret"] = client_secret
        if client_assertion_type is not UNSET:
            field_dict["client_assertion_type"] = client_assertion_type
        if client_assertion is not UNSET:
            field_dict["client_assertion"] = client_assertion
        if scope is not UNSET:
            field_dict["scope"] = scope
        if state is not UNSET:
            field_dict["state"] = state
        if code_challenge is not UNSET:
            field_dict["code_challenge"] = code_challenge
        if code_challenge_method is not UNSET:
            field_dict["code_challenge_method"] = code_challenge_method
        if resource is not UNSET:
            field_dict["resource"] = resource
        if nonce is not UNSET:
            field_dict["nonce"] = nonce
        if prompt is not UNSET:
            field_dict["prompt"] = prompt
        if max_age is not UNSET:
            field_dict["max_age"] = max_age
        if org_id is not UNSET:
            field_dict["org_id"] = org_id

        return field_dict

    @classmethod
    def from_dict(cls: type[T], src_dict: Mapping[str, Any]) -> T:
        d = dict(src_dict)
        response_type = d.pop("response_type")

        redirect_uri = d.pop("redirect_uri")

        client_id = d.pop("client_id", UNSET)

        client_secret = d.pop("client_secret", UNSET)

        client_assertion_type = d.pop("client_assertion_type", UNSET)

        client_assertion = d.pop("client_assertion", UNSET)

        scope = d.pop("scope", UNSET)

        state = d.pop("state", UNSET)

        code_challenge = d.pop("code_challenge", UNSET)

        code_challenge_method = d.pop("code_challenge_method", UNSET)

        resource = d.pop("resource", UNSET)

        nonce = d.pop("nonce", UNSET)

        prompt = d.pop("prompt", UNSET)

        max_age = d.pop("max_age", UNSET)

        org_id = d.pop("org_id", UNSET)

        pushed_authorization_request = cls(
            response_type=response_type,
            redirect_uri=redirect_uri,
            client_id=client_id,
            client_secret=client_secret,
            client_assertion_type=client_assertion_type,
            client_assertion=client_assertion,
            scope=scope,
            state=state,
            code_challenge=code_challenge,
            code_challenge_method=code_challenge_method,
            resource=resource,
            nonce=nonce,
            prompt=prompt,
            max_age=max_age,
            org_id=org_id,
        )

        pushed_authorization_request.additional_properties = d
        return pushed_authorization_request

    @property
    def additional_keys(self) -> list[str]:
        return list(self.additional_properties.keys())

    def __getitem__(self, key: str) -> Any:
        return self.additional_properties[key]

    def __setitem__(self, key: str, value: Any) -> None:
        self.additional_properties[key] = value

    def __delitem__(self, key: str) -> None:
        del self.additional_properties[key]

    def __contains__(self, key: str) -> bool:
        return key in self.additional_properties
