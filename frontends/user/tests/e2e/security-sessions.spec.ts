import { test, expect } from '@playwright/test'
import { setupMocks, loginUser } from './helpers/mock-api'

test.describe('Active Sessions Governance', () => {
  test.beforeEach(async ({ page }) => {
    await setupMocks(page)
    await loginUser(page)
  })

  test('lists active sessions with current badge, amr, IP, and User-Agent', async ({ page }) => {
    await page.goto('/security')

    const card = page.getByTestId('active-sessions-card')
    await expect(card).toBeVisible()

    const items = card.getByTestId('active-session-item')
    await expect(items).toHaveCount(2)
    await expect(items.nth(0)).toContainText('Chrome/130 (Current Browser)')
    await expect(items.nth(0)).toContainText('Current')
    await expect(items.nth(0)).toContainText('pwd mfa')
    await expect(items.nth(0)).toContainText('127.0.0.1')

    await expect(items.nth(1)).toContainText('Firefox/131 (Office Laptop)')
    await expect(items.nth(1)).toContainText('10.0.0.42')
  })

  test('revokes a non-current session after confirmation', async ({ page }) => {
    await page.goto('/security')

    const card = page.getByTestId('active-sessions-card')
    const items = card.getByTestId('active-session-item')
    await expect(items).toHaveCount(2)

    const deleteReqPromise = page.waitForRequest(
      (req) => req.method() === 'DELETE' && req.url().includes('/api/me/sessions/sid-other-e2e'),
    )
    await items.nth(1).getByTestId('session-revoke-button').click()

    const confirmBtn = page.getByTestId('confirm-dialog-confirm')
    await expect(confirmBtn).toBeVisible()
    await confirmBtn.click()

    await deleteReqPromise
    await expect(page.getByText('Session signed out.')).toBeVisible()
    await expect(items).toHaveCount(1)
    await expect(items.nth(0)).toContainText('Chrome/130 (Current Browser)')
  })

  test('revokes other sessions while keeping current session', async ({ page }) => {
    await page.goto('/security')

    const card = page.getByTestId('active-sessions-card')
    const items = card.getByTestId('active-session-item')
    await expect(items).toHaveCount(2)

    const deleteOthersPromise = page.waitForRequest(
      (req) =>
        req.method() === 'DELETE' &&
        req.url().includes('/api/me/sessions?exclude_current=true'),
    )
    await card.getByTestId('sessions-revoke-others-button').click()

    const confirmBtn = page.getByTestId('confirm-dialog-confirm')
    await expect(confirmBtn).toBeVisible()
    await confirmBtn.click()

    await deleteOthersPromise
    await expect(page.getByText('Signed out 1 other session(s).')).toBeVisible()
    await expect(items).toHaveCount(1)
    await expect(items.nth(0)).toContainText('Current')
  })

  test('revokes all sessions, clears tokens, and redirects to login', async ({ page }) => {
    await page.goto('/security')

    const card = page.getByTestId('active-sessions-card')
    await expect(card.getByTestId('active-session-item')).toHaveCount(2)

    const deleteAllPromise = page.waitForRequest(
      (req) =>
        req.method() === 'DELETE' &&
        new URL(req.url()).pathname === '/api/me/sessions' &&
        !req.url().includes('exclude_current'),
    )
    await card.getByTestId('sessions-revoke-all-button').click()

    const confirmBtn = page.getByTestId('confirm-dialog-confirm')
    await expect(confirmBtn).toBeVisible()
    await confirmBtn.click()

    await deleteAllPromise
    await expect(page).toHaveURL(/\/login/)
    const refreshToken = await page.evaluate(() => localStorage.getItem('refresh_token'))
    expect(refreshToken).toBeNull()
  })
})
