import { test, expect } from '@playwright/test'
import { setupMocks } from './helpers/mock-api'

// P2-5c: invite-only registration. The form learns the deployment mode from
// GET /api/register/info (mocked here — the real gate is covered by the
// backend integration suite). Open mode is the default config, asserted in
// the flag-off case via the absence of the field.
test.describe('Invite-Only Registration', () => {
  test('open deployment shows no invite-code field', async ({ page }) => {
    await setupMocks(page)
    await page.goto('/register')
    await page.waitForLoadState('networkidle')
    await expect(page.locator('[data-testid="invite-code"]')).toHaveCount(0)
  })

  test('invite-only deployment shows the field and submits it', async ({ page }) => {
    let capturedBody = ''
    await setupMocks(page)
    // Override AFTER the default mocks: later routes win (the project's
    // page.route ordering rule), and GET /api/register/info is served by the
    // default mocks unless we intercept it first here.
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
