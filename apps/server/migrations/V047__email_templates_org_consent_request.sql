-- V047 (P2-5a, roadmap I18): e-mail notifications for the organization
-- consent-request workflow.
--
-- Filing a consent request used to be visible only inside the portal queue:
-- the managers who must decide, and the requester waiting on the decision,
-- got no notification. Two template keys close that gap:
--   org_consent_request_filed    -> the org's owner/admin members
--   org_consent_request_decided  -> the requester (approved / rejected)
--
-- Same store and governance as V040 (email_templates): editable through the
-- admin API, save-time content policy, en + zh-CN seeds. These are
-- approval-class templates, so per roadmap decision D8 they carry NO org
-- branding variable and NO link variable (email.allow_org_logo governs
-- invitation templates only); the engine HTML-escapes every substituted
-- value. libs/drogon/src/services/EmailTemplateService.cc keeps a
-- compile-time copy of each row as the memory-mode / DB-unavailable fallback.
--
-- Idempotent (ON CONFLICT DO NOTHING): db-reset replays the whole chain and
-- existing deployments converge on the same defaults without clobbering
-- admin edits made after the first run.

INSERT INTO email_templates (template_key, locale, subject, body_html, body_text) VALUES
-- org_consent_request_filed / en
('org_consent_request_filed', 'en', 'Organization Consent Request Pending Approval',
 '<p>A new organization consent request is waiting for a manager decision.</p>'
  || '<p>Organization: <strong>{{org_name}}</strong><br>'
  || 'Application ID: <code>{{client_id}}</code><br>'
  || 'Requested by: {{requester_username}}</p>'
  || '<p>Sign in to the portal, open My Organizations, and review the pending consent '
  || 'requests of this organization. If you are not an owner or admin of this '
  || 'organization you can ignore this email.</p>',
 E'A new organization consent request is waiting for a manager decision.\n\n'
  || E'Organization: "{{org_name}}"\n'
  || E'Application ID: {{client_id}}\n'
  || E'Requested by: {{requester_username}}\n\n'
  || E'Sign in to the portal, open My Organizations, and review the pending consent '
  || E'requests of this organization. If you are not an owner or admin of this '
  || E'organization you can ignore this email.'),
-- org_consent_request_filed / zh-CN
('org_consent_request_filed', 'zh-CN', '组织授权申请待审批',
 '<p>组织 <strong>{{org_name}}</strong> 收到一条新的授权申请，等待管理员审批。</p>'
  || '<p>应用 ID：<code>{{client_id}}</code><br>申请人：{{requester_username}}</p>'
  || '<p>请登录门户，打开“我的组织”，在该组织下查看待处理的授权申请。如果您不是该组织的'
  || '所有者或管理员，请忽略本邮件。</p>',
 E'组织“{{org_name}}”收到一条新的授权申请，等待管理员审批。\n\n'
  || E'应用 ID：{{client_id}}\n'
  || E'申请人：{{requester_username}}\n\n'
  || E'请登录门户，打开“我的组织”，在该组织下查看待处理的授权申请。如果您不是该组织的'
  || E'所有者或管理员，请忽略本邮件。'),
-- org_consent_request_decided / en
('org_consent_request_decided', 'en', 'Your Organization Consent Request Was Decided',
 '<p>Your organization consent request has been decided.</p>'
  || '<p>Organization: <strong>{{org_name}}</strong><br>'
  || 'Application ID: <code>{{client_id}}</code><br>'
  || 'Decision: <strong>{{decision}}</strong></p>'
  || '<p>{{reject_reason}}</p>'
  || '<p>No further action is needed. If you did not file this request, contact an owner '
  || 'or admin of the organization.</p>',
 E'Your organization consent request has been decided.\n\n'
  || E'Organization: "{{org_name}}"\n'
  || E'Application ID: {{client_id}}\n'
  || E'Decision: {{decision}}\n'
  || E'{{reject_reason}}\n\n'
  || E'No further action is needed. If you did not file this request, contact an owner '
  || E'or admin of the organization.'),
-- org_consent_request_decided / zh-CN
('org_consent_request_decided', 'zh-CN', '您的组织授权申请已有审批结果',
 '<p>您提交的组织授权申请已有审批结果。</p>'
  || '<p>组织：<strong>{{org_name}}</strong><br>'
  || '应用 ID：<code>{{client_id}}</code><br>'
  || '结果：<strong>{{decision}}</strong></p>'
  || '<p>{{reject_reason}}</p>'
  || '<p>无需进一步操作。如果这不是您提交的申请，请联系该组织的所有者或管理员。</p>',
 E'您提交的组织授权申请已有审批结果。\n\n'
  || E'组织：“{{org_name}}”\n'
  || E'应用 ID：{{client_id}}\n'
  || E'结果：{{decision}}\n'
  || E'{{reject_reason}}\n\n'
  || E'无需进一步操作。如果这不是您提交的申请，请联系该组织的所有者或管理员。')
ON CONFLICT (template_key, locale) DO NOTHING;
