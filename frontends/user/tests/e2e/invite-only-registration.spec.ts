import { test, expect } from '@playwright/test'
import { setupMocks } from './helpers/mock-api'

// P2-5c: invite-only registration. The form learns the deployment mode from
// GET /api/register/info (mocked here — the real gate is covered by the
// backend integration suite).
test.describe('Invite-Only Registration', () => {
  test('open deployment shows no invite-code field', async ({ page }) => {
    await setupMocks(page)
    // Pin the mode explicitly: setupMocks does NOT cover /api/register/info,
    // so without this the discovery GET would pass through the vite proxy
    // to a real dev backend, whose config would decide the outcome (a
    // machine running with invite_only=true would fail this case
    // spuriously).
    await page.route('**/api/register/info', async (route) => {
      await route.fulfill({ status: 200, json: { invite_only: false } })
    })
    await page.goto('/register')
    await page.waitForLoadState('networkidle')
    await expect(page.locator('[data-testid="invite-code"]')).toHaveCount(0)
  })

  test('invite-only deployment shows the field and submits it', async ({ page }) => {
    let capturedBody = ''
    await setupMocks(page)
    // Override AFTER the default mocks: later routes win (the project's
    // page.route ordering rule). setupMocks does not cover
    // /api/register/info, so both the discovery GET and the submit POST are
    // pinned here explicitly.
    await page.route('**/api/register/info', async (route) => {
      await route.fulfill({ status: 200, json: { invite_only: true } })
    })
    await page.route('**/api/register', async (route) => {
      capturedBody = route.request().postData() ?? ''
      await route.fulfill({
        status: 200,
        json: { message: 'User registered successfully' },
      })
    })
    await page.goto('/register')
    await page.waitForLoadState('networkidle')

    const field = page.locator('[data-testid="invite-code"] input')
    await expect(field).toBeVisible()

    await page.locator('input[type="email"]').fill('invited@example.com')
    await page.locator('input[autocomplete="new-password"]').first().fill('password123')
    await page.locator('input[autocomplete="new-password"]').last().fill('password123')
    await field.fill('my-invite-code')
    await page.locator('button[type="submit"]').click()
    await expect(page.locator('text=Account created successfully')).toBeVisible()

    // The code rides on the wire (form-encoded).
    expect(capturedBody).toContain('invite_code=my-invite-code')
  })

  test('empty invite code is refused client-side without a submit', async ({ page }) => {
    let registerCalled = false
    await setupMocks(page)
    // Pin the mode: setupMocks does not cover /api/register/info (see the
    // first case).
    await page.route('**/api/register/info', async (route) => {
      await route.fulfill({ status: 200, json: { invite_only: true } })
    })
    await page.route('**/api/register', async (route) => {
      registerCalled = true
      await route.fulfill({ status: 200, json: { message: 'ok' } })
    })
    await page.goto('/register')
    await page.waitForLoadState('networkidle')

    await page.locator('input[type="email"]').fill('invited@example.com')
    await page.locator('input[autocomplete="new-password"]').first().fill('password123')
    await page.locator('input[autocomplete="new-password"]').last().fill('password123')
    await page.locator('button[type="submit"]').click()
    await expect(page.locator('text=An invitation code is required')).toBeVisible()
    expect(registerCalled).toBe(false)
  })
})
