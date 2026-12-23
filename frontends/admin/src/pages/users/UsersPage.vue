<script setup lang="ts">
import { ref, onMounted, computed } from 'vue'
import { useI18n } from 'vue-i18n'
import axios from 'axios'
import { normalizeError, type NormalizedError } from '../../services/errorAdapter'
import { getErrorMessage } from '../../services/messages'
import { usePermissionsStore } from '../../stores/permissions'
import AppConfirmDialog from '../../components/ui/AppConfirmDialog.vue'

const { t } = useI18n()
// AF-01: read-only delegates (users:read without users:write) see the list
// but not the write surface — the write probe decided at login.
const permissions = usePermissionsStore()
const canWriteUsers = computed(() => permissions.canWrite('users'))
const readOnlyTitle = computed(() => (canWriteUsers.value ? undefined : t('admin.users.readOnlyHint')))

const users = ref<any[]>([])
const loading = ref(true)
const showRoleModal = ref(false)
const showCreateModal = ref(false)
const showImportModal = ref(false)
const importCsvText = ref('username,email,password\n')
const importMode = ref<'dry_run' | 'commit'>('dry_run')
const importEmailVerified = ref(false)
const importing = ref(false)
const importReport = ref<any>(null)

async function runBulkImport() {
  if (!importCsvText.value.trim()) return
  importing.value = true
  importReport.value = null
  try {
    const resp = await axios.post('/api/admin/users/import', {
      csv: importCsvText.value,
      mode: importMode.value,
      email_verified: importEmailVerified.value,
    }, { headers: { 'Content-Type': 'application/json' } })
    importReport.value = resp.data
    if (importMode.value === 'commit') {
      showSuccess(t('admin.users.importDone', {
        created: resp.data.created ?? 0,
        skipped: resp.data.skipped ?? 0,
        failed: resp.data.failed ?? 0,
      }))
      await fetchUsers()
    }
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    importing.value = false
  }
}
const selectedUser = ref<any>(null)
// Role names checked in the assignment dialog.
const assignedRoles = ref<string[]>([])
const saving = ref(false)
// #158: catalog-backed errors are stored as NormalizedError and resolved at
// render time (errorText) so switching locale re-translates text on screen;
// plain strings (parameterized chrome copy via t()) keep snapshot semantics.
const errorMessage = ref<NormalizedError | string | null>(null)
const errorText = computed(() => {
  const e = errorMessage.value
  if (!e) return ''
  return typeof e === 'string' ? e : getErrorMessage(e.code)
})
const successMessage = ref('')

// Pagination + search/filter state
const currentPage = ref(1)
const perPage = ref(50)
const total = ref(0)
const totalPages = ref(0)
const searchQuery = ref('')
const roleFilter = ref('')
const lockedFilter = ref('')

// AF-02: the role catalog drives the filter, the create form and the
// assignment dialog, so a custom role can be picked as soon as it exists
// instead of waiting for this page to be edited. Only the admin role may
// read it (the shipped rbac rules keep /api/admin/roles behind the admin
// catch-all), so for a delegated account it stays empty: the filter falls
// back to the two built-in role names, and the dialogs say the list is
// unavailable rather than offering role names typed from memory.
const roleCatalog = ref<string[]>([])
const filterRoleNames = computed(() =>
  roleCatalog.value.length > 0 ? roleCatalog.value : ['admin', 'user'])

async function fetchRoleCatalog() {
  try {
    const resp = await axios.get('/api/admin/roles')
    roleCatalog.value = (resp.data.roles || [])
      .map((r: any) => String(r?.name || ''))
      .filter((name: string) => name.length > 0)
  } catch {
    // Not an error to surface: the page works with the fallback above.
  }
}

function toggled(list: string[], name: string): string[] {
  return list.includes(name) ? list.filter((r) => r !== name) : [...list, name]
}

// The assignment dialog's checkboxes: the catalog, plus any role the user
// already holds that the catalog does not list (it can be stale, or
// unreadable for a delegated account). Those are kept and sent back
// unchanged — silently dropping them would take roles away — so they are
// shown, checked and locked, rather than hidden.
const assignableRoles = computed(() => {
  const names = [...roleCatalog.value]
  for (const name of assignedRoles.value) {
    if (!names.includes(name)) names.push(name)
  }
  return names
})

// Create-user form state
const createForm = ref({
  username: '',
  password: '',
  email: '',
  // Left empty = the server's default role.
  roles: [] as string[],
  email_verified: false,
  mfa_enabled: false,
  // #145: the account must replace its password at first sign-in (the
  // server refuses to issue tokens until it does).
  must_change_password: false,
})

const hasPrev = computed(() => currentPage.value > 1)
const hasNext = computed(() => currentPage.value < totalPages.value)

function showError(msg: NormalizedError | string) {
  errorMessage.value = msg
  setTimeout(() => { errorMessage.value = null }, 5000)
}
function showSuccess(msg: string) {
  successMessage.value = msg
  setTimeout(() => { successMessage.value = '' }, 3000)
}

// #181: destructive actions route through the shared confirm dialog instead
// of native confirm() (which needed page.on('dialog') shims in the e2e suite).
const confirmOpen = ref(false)
const confirmMessage = ref('')
const confirmAction = ref<(() => Promise<void>) | null>(null)
function askConfirm(message: string, action: () => Promise<void>) {
  confirmMessage.value = message
  confirmAction.value = action
  confirmOpen.value = true
}
async function runConfirm() {
  confirmOpen.value = false
  const action = confirmAction.value
  confirmAction.value = null
  if (action) await action()
}

async function fetchUsers() {
  loading.value = true
  try {
    const params: Record<string, string | number> = {
      page: currentPage.value,
      per_page: perPage.value,
    }
    if (searchQuery.value) params.q = searchQuery.value
    if (roleFilter.value) params.role = roleFilter.value
    if (lockedFilter.value) params.locked = lockedFilter.value
    const resp = await axios.get('/api/admin/users', { params })
    users.value = resp.data.users || []
    total.value = resp.data.total || 0
    totalPages.value = resp.data.total_pages || 0
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    loading.value = false
  }
}

function applySearch() {
  currentPage.value = 1
  fetchUsers()
}

function goToPage(page: number) {
  if (page < 1 || page > totalPages.value) return
  currentPage.value = page
  fetchUsers()
}

function openRoleModal(user: any) {
  selectedUser.value = user
  // The list rows carry the user's role names; check exactly those.
  assignedRoles.value = Array.isArray(user.roles)
    ? user.roles.filter((r: unknown) => typeof r === 'string')
    : []
  showRoleModal.value = true
}

async function assignRoles() {
  if (!selectedUser.value || assignedRoles.value.length === 0) return
  saving.value = true
  try {
    await axios.put(`/api/admin/users/${selectedUser.value.id}/roles`, { roles: [...assignedRoles.value] }, {
      headers: { 'Content-Type': 'application/json' },
    })
    showRoleModal.value = false
    showSuccess(t('admin.users.rolesAssigned'))
    await fetchUsers()
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    saving.value = false
  }
}

async function createUser() {
  if (!createForm.value.username.trim() || !createForm.value.password.trim()) {
    showError(t('admin.users.usernamePasswordRequired'))
    return
  }
  if (createForm.value.password.length < 8) {
    showError(t('common.passwordMinLength'))
    return
  }
  saving.value = true
  try {
    const body: any = {
      username: createForm.value.username,
      password: createForm.value.password,
      email_verified: createForm.value.email_verified,
      mfa_enabled: createForm.value.mfa_enabled,
    }
    if (createForm.value.email) body.email = createForm.value.email
    if (createForm.value.roles.length > 0) body.roles = [...createForm.value.roles]
    // Sent only when asked for; left out, the flag keeps its default.
    if (createForm.value.must_change_password) body.must_change_password = true
    const resp = await axios.post('/api/admin/users', body, { headers: { 'Content-Type': 'application/json' } })
    showCreateModal.value = false
    createForm.value = {
      username: '',
      password: '',
      email: '',
      roles: [],
      email_verified: false,
      mfa_enabled: false,
      must_change_password: false,
    }
    // Gap-fix: surface partial failures instead of always reporting success —
    // the create response carries roles_failed/warning when role assignment
    // failed for some entries (UserAdminService).
    const failedRoles: string[] = resp.data?.roles_failed || []
    if (failedRoles.length > 0 || resp.data?.warning) {
      showError(t('admin.users.createdRolesFailed', {
        roles: failedRoles.join(', '),
        warning: resp.data?.warning ? ` — ${resp.data.warning}` : '',
      }))
    } else {
      showSuccess(t('admin.users.userCreated'))
    }
    await fetchUsers()
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    saving.value = false
  }
}

function deleteUser(user: any) {
  askConfirm(t('admin.users.deleteConfirm', { name: user.username }), async () => {
    try {
      const resp = await axios.delete(`/api/admin/users/${user.id}`)
      // Gap-fix: the delete response reports whether tokens were revoked; a
      // tokens_revoked=false + warning means some tokens may outlive the user
      // row — surface it instead of a blanket success.
      if (resp.data?.tokens_revoked === false) {
        showError(t('admin.users.deletedRevokeIssue', {
          detail: resp.data?.warning || t('admin.users.someTokensNotRevoked'),
        }))
      } else {
        showSuccess(t('admin.users.userDeleted'))
      }
      await fetchUsers()
    } catch (e: unknown) {
      showError(normalizeError(e))
    }
  })
}

onMounted(() => {
  fetchUsers()
  fetchRoleCatalog()
})
</script>

<template>
  <div>
    <div class="flex items-center justify-between mb-6">
      <h2 class="text-2xl font-bold text-neutral-900">
        {{ $t('admin.users.title') }}
      </h2>
      <div class="flex items-center gap-2">
        <button
          class="px-4 py-2 border border-neutral-300 text-neutral-700 rounded-md text-sm hover:bg-neutral-50
                 disabled:opacity-50 disabled:cursor-not-allowed"
          data-testid="users-import-button"
          :disabled="!canWriteUsers"
          :title="readOnlyTitle"
          @click="showImportModal = true; importReport = null"
        >
          {{ $t('admin.users.bulkImport') }}
        </button>
        <button
          class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700
                 disabled:opacity-50 disabled:cursor-not-allowed"
          data-testid="users-create-button"
          :disabled="!canWriteUsers"
          :title="readOnlyTitle"
          @click="showCreateModal = true"
        >
          {{ $t('admin.users.create') }}
        </button>
      </div>
    </div>

    <div
      v-if="errorText"
      class="mb-4 p-3 bg-error-50 border border-error-200 text-error-700 rounded-md text-sm"
    >
      {{ errorText }}
    </div>
    <div
      v-if="successMessage"
      class="mb-4 p-3 bg-success-50 border border-success-200 text-success-700 rounded-md text-sm"
    >
      {{ successMessage }}
    </div>

    <!-- Search + filter bar -->
    <div class="mb-4 flex flex-wrap items-center gap-3">
      <input
        v-model="searchQuery"
        class="px-3 py-2 border border-neutral-300 rounded-md text-sm w-64"
        :placeholder="$t('admin.users.searchPlaceholder')"
        @keyup.enter="applySearch"
      >
      <select
        v-model="roleFilter"
        data-testid="users-role-filter"
        class="px-3 py-2 border border-neutral-300 rounded-md text-sm"
        @change="applySearch"
      >
        <option value="">
          {{ $t('admin.users.allRoles') }}
        </option>
        <option
          v-for="name in filterRoleNames"
          :key="name"
          :value="name"
        >{{ name }}</option>
      </select>
      <select
        v-model="lockedFilter"
        class="px-3 py-2 border border-neutral-300 rounded-md text-sm"
        @change="applySearch"
      >
        <option value="">
          {{ $t('admin.users.allStatus') }}
        </option>
        <option value="true">
          {{ $t('admin.users.locked') }}
        </option>
        <option value="false">
          {{ $t('admin.users.active') }}
        </option>
      </select>
      <button
        class="px-4 py-2 bg-neutral-100 text-neutral-700 rounded-md text-sm hover:bg-neutral-200"
        @click="applySearch"
      >
        {{ $t('common.search') }}
      </button>
    </div>

    <div
      v-if="loading"
      class="text-center py-12 text-neutral-500"
    >
      {{ $t('common.loading') }}
    </div>

    <div
      v-else
      class="bg-surface shadow rounded-lg overflow-hidden"
    >
      <table class="min-w-full divide-y divide-neutral-200">
        <thead class="bg-neutral-50">
          <tr>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              ID
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('common.username') }}
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('common.email') }}
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('admin.users.verified') }}
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              MFA
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('common.actions') }}
            </th>
          </tr>
        </thead>
        <tbody class="bg-surface divide-y divide-neutral-200">
          <tr
            v-for="user in users"
            :key="user.id"
            class="hover:bg-neutral-50"
          >
            <td class="px-6 py-3 text-sm text-neutral-400">
              {{ user.id }}
            </td>
            <td class="px-6 py-3 text-sm font-medium text-neutral-900">
              {{ user.username }}
            </td>
            <td class="px-6 py-3 text-sm text-neutral-500">
              {{ user.email || '—' }}
            </td>
            <td class="px-6 py-3">
              <span
                class="px-2 py-1 text-xs rounded-full"
                :class="user.email_verified ? 'bg-success-100 text-success-700' : 'bg-warning-100 text-warning-700'"
              >
                {{ user.email_verified ? $t('admin.users.verified') : $t('admin.users.pending') }}
              </span>
            </td>
            <td class="px-6 py-3">
              <span
                class="px-2 py-1 text-xs rounded-full"
                :class="user.mfa_enabled ? 'bg-success-100 text-success-700' : 'bg-neutral-100 text-neutral-600'"
              >
                {{ user.mfa_enabled ? $t('admin.users.enabled') : $t('admin.users.off') }}
              </span>
            </td>
            <td class="px-6 py-3 text-sm">
              <!-- AF-01: write actions are disabled (not hidden) for a
                   read-only delegate, with the reason in the tooltip. -->
              <button
                class="text-brand-600 hover:text-brand-900 mr-3 disabled:opacity-50 disabled:cursor-not-allowed"
                data-testid="users-assign-roles-button"
                :disabled="!canWriteUsers"
                :title="readOnlyTitle"
                @click="openRoleModal(user)"
              >
                {{ $t('admin.users.assignRoles') }}
              </button>
              <router-link
                :to="{ name: 'user-detail', params: { id: user.id } }"
                class="text-neutral-600 hover:text-neutral-900 mr-3"
              >
                {{ $t('admin.users.details') }}
              </router-link>
              <button
                class="text-error-600 hover:text-error-700 disabled:opacity-50 disabled:cursor-not-allowed"
                data-testid="users-delete-button"
                :disabled="!canWriteUsers"
                :title="readOnlyTitle"
                @click="deleteUser(user)"
              >
                {{ $t('common.delete') }}
              </button>
            </td>
          </tr>
        </tbody>
      </table>

      <!-- Pagination controls -->
      <div
        v-if="totalPages > 1"
        class="px-6 py-3 bg-neutral-50 flex items-center justify-between border-t border-neutral-200"
      >
        <span class="text-sm text-neutral-600">
          {{ $t('admin.users.paginationSummary', { total, current: currentPage, totalPages }) }}
        </span>
        <div class="flex gap-2">
          <button
            :disabled="!hasPrev"
            class="px-3 py-1.5 border border-neutral-300 rounded-md text-sm disabled:opacity-50 disabled:cursor-not-allowed hover:bg-neutral-100"
            @click="goToPage(currentPage - 1)"
          >
            {{ $t('common.previous') }}
          </button>
          <button
            :disabled="!hasNext"
            class="px-3 py-1.5 border border-neutral-300 rounded-md text-sm disabled:opacity-50 disabled:cursor-not-allowed hover:bg-neutral-100"
            @click="goToPage(currentPage + 1)"
          >
            {{ $t('common.next') }}
          </button>
        </div>
      </div>
    </div>

    <!-- Create User Modal -->
    <div
      v-if="showCreateModal"
      class="fixed inset-0 bg-black/50 flex items-center justify-center z-50"
    >
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-md">
        <h3 class="text-lg font-semibold mb-4">
          {{ $t('admin.users.createTitle') }}
        </h3>
        <div class="space-y-4">
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.users.usernameRequired') }}</label>
            <input
              v-model="createForm.username"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              placeholder="newuser"
            >
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.users.passwordRequired') }}</label>
            <input
              v-model="createForm.password"
              type="password"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              placeholder="••••••••"
            >
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('common.email') }}</label>
            <input
              v-model="createForm.email"
              type="email"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              placeholder="user@example.com"
            >
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.users.rolesLabel') }}</label>
            <div
              class="mt-2 flex flex-wrap gap-x-6 gap-y-2"
              data-testid="create-user-roles"
            >
              <label
                v-for="name in roleCatalog"
                :key="name"
                class="flex items-center gap-2 text-sm text-neutral-700"
              >
                <input
                  type="checkbox"
                  :checked="createForm.roles.includes(name)"
                  :data-testid="`create-user-role-${name}`"
                  class="rounded border-neutral-300 text-brand-600"
                  @change="createForm.roles = toggled(createForm.roles, name)"
                >
                {{ name }}
              </label>
            </div>
            <p
              v-if="roleCatalog.length === 0"
              class="mt-1 text-xs text-neutral-500"
            >
              {{ $t('admin.users.rolesUnavailable') }}
            </p>
            <p class="mt-1 text-xs text-neutral-500">
              {{ $t('admin.users.defaultRolesHint') }}
            </p>
          </div>
          <div class="flex flex-wrap gap-6">
            <label class="flex items-center gap-2 text-sm text-neutral-700">
              <input
                v-model="createForm.email_verified"
                type="checkbox"
                class="rounded border-neutral-300 text-brand-600"
              >
              {{ $t('admin.users.emailVerified') }}
            </label>
            <label class="flex items-center gap-2 text-sm text-neutral-700">
              <input
                v-model="createForm.mfa_enabled"
                type="checkbox"
                class="rounded border-neutral-300 text-brand-600"
              >
              {{ $t('admin.users.mfaEnabled') }}
            </label>
            <!-- AF-03 (#145): the account replaces its password at first
                 sign-in — for accounts created on someone's behalf. -->
            <label class="flex items-center gap-2 text-sm text-neutral-700">
              <input
                v-model="createForm.must_change_password"
                type="checkbox"
                data-testid="create-user-must-change-password"
                class="rounded border-neutral-300 text-brand-600"
              >
              {{ $t('admin.users.firstSignInChange') }}
            </label>
          </div>
        </div>
        <div class="flex justify-end space-x-3 mt-6">
          <button
            class="px-4 py-2 border border-neutral-300 rounded-md text-sm"
            @click="showCreateModal = false"
          >
            {{ $t('common.cancel') }}
          </button>
          <button
            :disabled="saving"
            class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            @click="createUser"
          >
            {{ saving ? $t('common.creating') : $t('admin.users.createTitle') }}
          </button>
        </div>
      </div>
    </div>

    <!-- Role Assignment Modal -->
    <div
      v-if="showRoleModal"
      class="fixed inset-0 bg-black/50 flex items-center justify-center z-50"
    >
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-md">
        <h3 class="text-lg font-semibold mb-2">
          {{ $t('admin.users.assignRolesTitle') }}
        </h3>
        <p class="text-sm text-neutral-600 mb-4">
          {{ $t('admin.users.userPrefix') }} <strong>{{ selectedUser?.username }}</strong>
        </p>
        <div>
          <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.users.rolesLabel') }}</label>
          <div
            class="mt-2 flex flex-col gap-2"
            data-testid="assign-user-roles"
          >
            <label
              v-for="name in assignableRoles"
              :key="name"
              class="flex items-center gap-2 text-sm text-neutral-700"
            >
              <input
                type="checkbox"
                :checked="assignedRoles.includes(name)"
                :disabled="!roleCatalog.includes(name)"
                :title="roleCatalog.includes(name) ? undefined : $t('admin.users.roleKept')"
                :data-testid="`assign-user-role-${name}`"
                class="rounded border-neutral-300 text-brand-600 disabled:opacity-50"
                @change="assignedRoles = toggled(assignedRoles, name)"
              >
              {{ name }}
            </label>
            <p
              v-if="assignedRoles.some((name) => !roleCatalog.includes(name))"
              class="mt-1 text-xs text-neutral-500"
            >
              {{ $t('admin.users.roleKept') }}
            </p>
          </div>
          <p
            v-if="roleCatalog.length === 0"
            class="mt-1 text-xs text-neutral-500"
            data-testid="assign-user-roles-unavailable"
          >
            {{ $t('admin.users.rolesUnavailable') }}
          </p>
        </div>
        <div class="flex justify-end space-x-3 mt-4">
          <button
            class="px-4 py-2 border border-neutral-300 rounded-md text-sm"
            @click="showRoleModal = false"
          >
            {{ $t('common.cancel') }}
          </button>
          <button
            :disabled="saving || assignedRoles.length === 0"
            data-testid="assign-user-roles-save"
            class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            @click="assignRoles"
          >
            {{ saving ? $t('common.saving') : $t('admin.users.saveRoles') }}
          </button>
        </div>
      </div>
    </div>

    <!-- Bulk CSV Import Modal -->
    <div
      v-if="showImportModal"
      class="fixed inset-0 bg-black/50 flex items-center justify-center z-50"
    >
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-xl space-y-4">
        <h3 class="text-lg font-semibold text-neutral-900">{{ $t('admin.users.bulkImportTitle') }}</h3>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ $t('admin.users.bulkImportCsvLabel') }}</label>
          <textarea
            v-model="importCsvText"
            rows="6"
            class="w-full px-3 py-2 border border-neutral-300 rounded-md text-xs font-mono"
          />
        </div>
        <div class="flex items-center gap-4 text-sm">
          <label class="flex items-center gap-1.5">
            <input v-model="importMode" type="radio" value="dry_run">
            {{ $t('admin.users.importDryRun') }}
          </label>
          <label class="flex items-center gap-1.5">
            <input v-model="importMode" type="radio" value="commit">
            {{ $t('admin.users.importCommit') }}
          </label>
          <label class="flex items-center gap-1.5 ml-auto">
            <input v-model="importEmailVerified" type="checkbox" class="rounded border-neutral-300">
            {{ $t('admin.users.emailVerified') }}
          </label>
        </div>
        <div v-if="importReport" class="p-3 bg-neutral-50 border border-neutral-200 rounded text-xs space-y-1">
          <p class="font-medium text-neutral-800">
            {{ $t('admin.users.importDone', { created: importReport.created ?? 0, skipped: importReport.skipped ?? 0, failed: importReport.failed ?? 0 }) }}
          </p>
        </div>
        <div class="flex justify-end gap-2 pt-2">
          <button class="px-4 py-2 border border-neutral-300 rounded-md text-sm" @click="showImportModal = false">
            {{ $t('common.cancel') }}
          </button>
          <button
            :disabled="importing"
            class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            @click="runBulkImport"
          >
            {{ importing ? $t('common.loading') : $t('admin.users.bulkImportRun') }}
          </button>
        </div>
      </div>
    </div>

    <AppConfirmDialog
      :open="confirmOpen"
      :message="confirmMessage"
      danger
      @confirm="runConfirm"
      @cancel="confirmOpen = false"
    />
  </div>
</template>
