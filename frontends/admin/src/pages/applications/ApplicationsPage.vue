<script setup lang="ts">
import { ref, computed, onMounted } from 'vue'
import { useI18n } from 'vue-i18n'
import axios from 'axios'
import { normalizeError, type NormalizedError } from '../../services/errorAdapter'
import { getErrorMessage } from '../../services/messages'
import AppEmptyState from '../../components/ui/AppEmptyState.vue'
import AppConfirmDialog from '../../components/ui/AppConfirmDialog.vue'

const { t } = useI18n()

const clients = ref<any[]>([])
const loading = ref(true)
const page = ref(1)
const perPage = ref(50)
const total = ref(0)
const totalPages = computed(() => Math.max(1, Math.ceil(total.value / perPage.value)))
const showCreateModal = ref(false)
const showSecretModal = ref(false)
const newClientSecret = ref('')
// #158: catalog-backed errors are stored as NormalizedError and resolved at
// render time (errorText) so switching locale re-translates text on screen;
// plain strings (parameterized chrome copy via t()) keep snapshot semantics.
const errorMessage = ref<NormalizedError | string | null>(null)
const errorText = computed(() => {
  const e = errorMessage.value
  if (!e) return ''
  return typeof e === 'string' ? e : getErrorMessage(e.code)
})
const createForm = ref({
  name: '',
  client_type: 'CONFIDENTIAL',
  redirect_uris: '',
  grant_types: ['authorization_code'] as string[],
  backchannel_logout_uri: '',
})
const creating = ref(false)

// P1-7 (#284): RFC 7591 dynamic registration form. Distinct surface from the
// admin-API create modal on purpose — it exercises the standard endpoint
// (POST /oauth2/register, admin-gated) exactly as an integrator would. NO
// logo_uri field: the DCR body does not process it (admin-edit and portal
// surfaces own that write path — P1-1).
const showDcrModal = ref(false)
const registering = ref(false)
const DCR_FORM_DEFAULTS = () => ({
  client_name: '',
  client_type: 'CONFIDENTIAL',
  token_endpoint_auth_method: 'client_secret_basic',
  redirect_uris: '',
  grant_types: ['authorization_code'] as string[],
  post_logout_redirect_uris: '',
})
const dcrForm = ref(DCR_FORM_DEFAULTS())

// RFC 7591 grant vocabulary only — no device code (the endpoint rejects it).
const DCR_GRANT_TYPES = computed(() =>
  AVAILABLE_GRANT_TYPES.value.filter(
    (gt) => gt.value !== 'urn:ietf:params:oauth:grant-type:device_code',
  ),
)

const DCR_AUTH_METHODS = computed(() => [
  { value: 'client_secret_basic', label: t('admin.applications.dcrAuthBasic') },
  { value: 'client_secret_post', label: t('admin.applications.dcrAuthPost') },
  { value: 'none', label: t('admin.applications.dcrAuthNone') },
])

function onDcrTypeChange() {
  // F-017: PUBLIC clients have no secret — the server only accepts 'none'.
  if (dcrForm.value.client_type === 'PUBLIC') {
    dcrForm.value.token_endpoint_auth_method = 'none'
  } else if (dcrForm.value.token_endpoint_auth_method === 'none') {
    dcrForm.value.token_endpoint_auth_method = 'client_secret_basic'
  }
}

function splitUriList(value: string): string[] {
  return value
    .split(',')
    .map((uri) => uri.trim())
    .filter(Boolean)
}

async function registerViaDcr() {
  if (dcrForm.value.grant_types.length === 0) {
    showError(t('admin.applications.selectGrantType'))
    return
  }
  if (dcrForm.value.client_type === 'CONFIDENTIAL' && splitUriList(dcrForm.value.redirect_uris).length === 0) {
    showError(t('admin.applications.dcrRedirectRequired'))
    return
  }
  registering.value = true
  try {
    const resp = await axios.post(
      '/oauth2/register',
      {
        client_name: dcrForm.value.client_name,
        client_type: dcrForm.value.client_type,
        token_endpoint_auth_method: dcrForm.value.token_endpoint_auth_method,
        redirect_uris: splitUriList(dcrForm.value.redirect_uris),
        grant_types: dcrForm.value.grant_types,
        post_logout_redirect_uris: splitUriList(dcrForm.value.post_logout_redirect_uris),
      },
      { headers: { 'Content-Type': 'application/json' } },
    )
    // Same display-once semantics as the portal's My Applications.
    newClientSecret.value = resp.data.client_secret || ''
    showDcrModal.value = false
    showSecretModal.value = true
    dcrForm.value = DCR_FORM_DEFAULTS()
    await fetchClients()
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    registering.value = false
  }
}

// Grant-type checkboxes: labels/descriptions follow the active locale.
const AVAILABLE_GRANT_TYPES = computed(() => [
  { value: 'authorization_code', label: t('admin.applications.grantTypeOptions.authorizationCode.label'), description: t('admin.applications.grantTypeOptions.authorizationCode.description') },
  { value: 'refresh_token', label: t('admin.applications.grantTypeOptions.refreshToken.label'), description: t('admin.applications.grantTypeOptions.refreshToken.description') },
  { value: 'client_credentials', label: t('admin.applications.grantTypeOptions.clientCredentials.label'), description: t('admin.applications.grantTypeOptions.clientCredentials.description') },
  { value: 'urn:ietf:params:oauth:grant-type:device_code', label: t('admin.applications.grantTypeOptions.deviceCode.label'), description: t('admin.applications.grantTypeOptions.deviceCode.description') },
])

// Inline error banner (replaces native alert for backend errors, Req 10.6).
function showError(msg: NormalizedError | string) {
  errorMessage.value = msg
  setTimeout(() => { errorMessage.value = null }, 5000)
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

async function fetchClients() {
  loading.value = true
  try {
    const resp = await axios.get('/api/admin/clients', {
      params: { page: page.value, per_page: perPage.value },
    })
    clients.value = resp.data.clients || []
    total.value = typeof resp.data.total === 'number' ? resp.data.total : clients.value.length
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    loading.value = false
  }
}

async function createClient() {
  if (createForm.value.grant_types.length === 0) {
    showError(t('admin.applications.selectGrantType'))
    return
  }
  creating.value = true
  try {
    const body = {
      name: createForm.value.name,
      client_type: createForm.value.client_type,
      redirect_uris: createForm.value.redirect_uris,
      allowed_grant_types: createForm.value.grant_types.join(','),
      backchannel_logout_uri: createForm.value.backchannel_logout_uri,
    }
    const resp = await axios.post('/api/admin/clients', body, {
      headers: { 'Content-Type': 'application/json' },
    })
    newClientSecret.value = resp.data.client_secret || ''
    showCreateModal.value = false
    showSecretModal.value = true
    createForm.value = { name: '', client_type: 'CONFIDENTIAL', redirect_uris: '', grant_types: ['authorization_code'], backchannel_logout_uri: '' }
    await fetchClients()
  } catch (e: unknown) {
    // Req 10.3/10.6: normalize via Frontend_Error_Module, no native alert.
    showError(normalizeError(e))
  } finally {
    creating.value = false
  }
}

function deleteClient(clientId: string) {
  askConfirm(t('admin.applications.deleteConfirm', { name: clientId }), async () => {
    try {
      await axios.delete(`/api/admin/clients/${clientId}`)
      await fetchClients()
    } catch (e: unknown) {
      showError(normalizeError(e))
    }
  })
}

function resetSecret(clientId: string) {
  askConfirm(t('admin.applications.resetSecretConfirm', { name: clientId }), async () => {
    try {
      const resp = await axios.post(`/api/admin/clients/${clientId}/reset-secret`)
      newClientSecret.value = resp.data.client_secret || ''
      showSecretModal.value = true
    } catch (e: unknown) {
      showError(normalizeError(e))
    }
  })
}

// v1.4.0 open platform governance: suspend/resume self-registered apps.
// The status lives on the owners row; admin-seeded clients have none.
// The message and endpoint use the action decided at click time.
function setSuspended(client: any, suspended: boolean) {
  const action = suspended ? 'suspend' : 'resume'
  askConfirm(t(`admin.applications.${action}Confirm`, { name: client.name || client.client_id }), async () => {
    try {
      await axios.post(`/api/admin/clients/${client.client_id}/${action}`)
      await fetchClients()
    } catch (e: unknown) {
      showError(normalizeError(e))
    }
  })
}

function ownerLabel(client: any): string {
  if (!client.owner) return ''
  if (client.owner.org_name) return client.owner.org_name
  return client.owner.creator_name || `#${client.owner.creator_user_id}`
}

onMounted(fetchClients)
</script>

<template>
  <div>
    <div class="flex justify-between items-center mb-6">
      <h2 class="text-2xl font-bold text-neutral-900">
        {{ $t('admin.applications.title') }}
      </h2>
      <div class="flex gap-2">
        <button
          class="px-4 py-2 border border-brand-600 text-brand-600 rounded-md hover:bg-brand-50 text-sm font-medium"
          @click="showDcrModal = true"
        >
          {{ $t('admin.applications.dcrRegister') }}
        </button>
        <button
          class="px-4 py-2 bg-brand-600 text-white rounded-md hover:bg-brand-700 text-sm font-medium"
          @click="showCreateModal = true"
        >
          {{ $t('admin.applications.create') }}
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
      v-if="loading"
      class="text-center py-12 text-neutral-500"
    >
      {{ $t('common.loading') }}
    </div>

    <AppEmptyState
      v-else-if="clients.length === 0"
      :title="$t('admin.applications.emptyTitle')"
      :description="$t('admin.applications.emptyDescription')"
      :action-label="$t('admin.applications.emptyAction')"
      @action="showCreateModal = true"
    />

    <div
      v-else
      class="bg-surface shadow rounded-lg overflow-hidden"
    >
      <table class="min-w-full divide-y divide-neutral-200">
        <thead class="bg-neutral-50">
          <tr>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('common.name') }}
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('admin.applications.clientId') }}
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('common.type') }}
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('admin.applications.owner') }}
            </th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
              {{ $t('common.actions') }}
            </th>
          </tr>
        </thead>
        <tbody class="bg-surface divide-y divide-neutral-200">
          <tr
            v-for="client in clients"
            :key="client.client_id"
            class="hover:bg-neutral-50"
          >
            <td class="px-6 py-3 text-sm font-medium text-neutral-900">
              <router-link
                :to="{ name: 'application-detail', params: { id: client.client_id } }"
                class="text-brand-600 hover:text-brand-800 hover:underline"
              >
                {{ client.name || client.client_id }}
              </router-link>
            </td>
            <td class="px-6 py-3 text-sm text-neutral-500 font-mono text-xs">
              {{ client.client_id }}
            </td>
            <td class="px-6 py-3">
              <span
                class="px-2 py-1 text-xs rounded-full"
                :class="client.client_type === 'PUBLIC' ? 'bg-brand-100 text-brand-800' : 'bg-info-100 text-info-700'"
              >
                {{ client.client_type }}
              </span>
            </td>
            <td class="px-6 py-3 text-sm">
              <template v-if="client.owner">
                <span
                  class="px-1.5 py-0.5 text-[10px] font-semibold rounded bg-success-50 text-success-700 border border-success-200 mr-1.5"
                  :title="$t('admin.applications.selfRegistered')"
                >{{ $t('admin.applications.selfRegisteredShort') }}</span>
                <span
                  class="text-neutral-700"
                  :class="client.owner.status === 'suspended' ? 'line-through text-neutral-400' : ''"
                >{{ ownerLabel(client) }}</span>
              </template>
              <span
                v-else
                class="text-xs text-neutral-400"
              >{{ $t('admin.applications.adminManaged') }}</span>
            </td>
            <td class="px-6 py-3 text-sm space-x-2">
              <button
                v-if="client.client_type === 'CONFIDENTIAL'"
                class="px-2 py-1 rounded text-brand-600 hover:bg-brand-50 hover:text-brand-800 font-medium transition-colors"
                @click="resetSecret(client.client_id)"
              >
                {{ $t('admin.applications.resetSecret') }}
              </button>
              <button
                v-if="client.owner && client.owner.status !== 'suspended'"
                class="px-2 py-1 rounded text-warning-600 hover:bg-warning-50 font-medium transition-colors"
                @click="setSuspended(client, true)"
              >
                {{ $t('admin.applications.suspend') }}
              </button>
              <button
                v-if="client.owner && client.owner.status === 'suspended'"
                class="px-2 py-1 rounded text-success-600 hover:bg-success-50 font-medium transition-colors"
                @click="setSuspended(client, false)"
              >
                {{ $t('admin.applications.resume') }}
              </button>
              <button
                class="px-2 py-1 rounded text-error-600 hover:bg-error-50 hover:text-error-700 font-medium transition-colors"
                @click="deleteClient(client.client_id)"
              >
                {{ $t('common.delete') }}
              </button>
            </td>
          </tr>
        </tbody>
      </table>

      <!-- Pagination (#541 / F-10) -->
      <div
        v-if="total > perPage || page > 1"
        class="px-4 py-3 border-t flex justify-between items-center"
        data-testid="applications-pagination"
      >
        <button
          :disabled="page <= 1"
          class="text-sm text-brand-600 disabled:text-neutral-400"
          @click="page > 1 && (page--, fetchClients())"
        >
          {{ $t('common.previousArrow') }}
        </button>
        <span class="text-sm text-neutral-500">{{ $t('admin.tokens.pageTotal', { page, total }) }}</span>
        <button
          :disabled="page >= totalPages"
          class="text-sm text-brand-600 disabled:text-neutral-400"
          @click="page < totalPages && (page++, fetchClients())"
        >
          {{ $t('common.nextArrow') }}
        </button>
      </div>
    </div>

    <!-- Create Modal -->
    <div
      v-if="showCreateModal"
      class="fixed inset-0 bg-black/50 flex items-center justify-center z-50"
    >
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-md">
        <h3 class="text-lg font-semibold mb-4">
          {{ $t('admin.applications.createTitle') }}
        </h3>
        <form
          class="space-y-4"
          @submit.prevent="createClient"
        >
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.applications.nameLabel') }}</label>
            <input
              v-model="createForm.name"
              required
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              :placeholder="$t('admin.applications.namePlaceholder')"
            >
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('common.type') }}</label>
            <select
              v-model="createForm.client_type"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
            >
              <option value="CONFIDENTIAL">
                {{ $t('admin.applications.confidential') }}
              </option>
              <option value="PUBLIC">
                {{ $t('admin.applications.public') }}
              </option>
            </select>
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.applications.redirectUrisComma') }}</label>
            <input
              v-model="createForm.redirect_uris"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              placeholder="https://myapp.com/callback"
            >
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.applications.backchannelLabel') }}</label>
            <input
              v-model="createForm.backchannel_logout_uri"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              placeholder="https://rp.example.com/backchannel-logout"
            >
            <p class="mt-1 text-xs text-neutral-500">
              {{ $t('admin.applications.backchannelHint') }}
            </p>
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-2">{{ $t('admin.applications.grantTypes') }}</label>
            <div class="space-y-2">
              <label
                v-for="gt in AVAILABLE_GRANT_TYPES"
                :key="gt.value"
                class="flex items-start gap-2 cursor-pointer"
              >
                <input
                  v-model="createForm.grant_types"
                  type="checkbox"
                  :value="gt.value"
                  class="mt-0.5 h-4 w-4 rounded border-neutral-300 text-brand-600 focus:ring-brand-500"
                >
                <div>
                  <span class="text-sm font-medium text-neutral-700">{{ gt.label }}</span>
                  <p class="text-xs text-neutral-500">{{ gt.description }}</p>
                </div>
              </label>
            </div>
          </div>
          <div class="flex justify-end space-x-3 pt-2">
            <button
              type="button"
              class="px-4 py-2 border border-neutral-300 rounded-md text-sm"
              @click="showCreateModal = false"
            >
              {{ $t('common.cancel') }}
            </button>
            <button
              type="submit"
              :disabled="creating"
              class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            >
              {{ creating ? $t('common.creating') : $t('common.create') }}
            </button>
          </div>
        </form>
      </div>
    </div>

    <!-- RFC 7591 Dynamic Registration Modal (P1-7 #284) -->
    <div
      v-if="showDcrModal"
      class="fixed inset-0 bg-black/50 flex items-center justify-center z-50"
    >
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-md">
        <h3 class="text-lg font-semibold mb-1">
          {{ $t('admin.applications.dcrTitle') }}
        </h3>
        <p class="text-xs text-neutral-500 mb-4">
          {{ $t('admin.applications.dcrHint') }}
        </p>
        <form
          class="space-y-4"
          @submit.prevent="registerViaDcr"
        >
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.applications.nameLabel') }}</label>
            <input
              v-model="dcrForm.client_name"
              required
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              :placeholder="$t('admin.applications.namePlaceholder')"
            >
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('common.type') }}</label>
            <select
              v-model="dcrForm.client_type"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              @change="onDcrTypeChange"
            >
              <option value="CONFIDENTIAL">
                {{ $t('admin.applications.confidential') }}
              </option>
              <option value="PUBLIC">
                {{ $t('admin.applications.public') }}
              </option>
            </select>
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.applications.authMethodLabel') }}</label>
            <select
              v-model="dcrForm.token_endpoint_auth_method"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              :disabled="dcrForm.client_type === 'PUBLIC'"
            >
              <option
                v-for="m in DCR_AUTH_METHODS"
                :key="m.value"
                :value="m.value"
              >
                {{ m.label }}
              </option>
            </select>
            <p class="mt-1 text-xs text-neutral-500">
              {{ $t('admin.applications.dcrAuthMethodHint') }}
            </p>
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.applications.redirectUrisComma') }}</label>
            <input
              v-model="dcrForm.redirect_uris"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              placeholder="https://myapp.com/callback"
            >
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700">{{ $t('admin.applications.dcrPostLogoutLabel') }}</label>
            <input
              v-model="dcrForm.post_logout_redirect_uris"
              class="mt-1 block w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
              placeholder="https://myapp.com/"
            >
            <p class="mt-1 text-xs text-neutral-500">
              {{ $t('admin.applications.dcrPostLogoutHint') }}
            </p>
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-2">{{ $t('admin.applications.grantTypes') }}</label>
            <div class="space-y-2">
              <label
                v-for="gt in DCR_GRANT_TYPES"
                :key="gt.value"
                class="flex items-start gap-2 cursor-pointer"
              >
                <input
                  v-model="dcrForm.grant_types"
                  type="checkbox"
                  :value="gt.value"
                  class="mt-0.5 h-4 w-4 rounded border-neutral-300 text-brand-600 focus:ring-brand-500"
                >
                <div>
                  <span class="text-sm font-medium text-neutral-700">{{ gt.label }}</span>
                  <p class="text-xs text-neutral-500">{{ gt.description }}</p>
                </div>
              </label>
            </div>
          </div>
          <div class="flex justify-end space-x-3 pt-2">
            <button
              type="button"
              class="px-4 py-2 border border-neutral-300 rounded-md text-sm"
              @click="showDcrModal = false"
            >
              {{ $t('common.cancel') }}
            </button>
            <button
              type="submit"
              :disabled="registering"
              class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            >
              {{ registering ? $t('admin.applications.dcrRegistering') : $t('admin.applications.dcrSubmit') }}
            </button>
          </div>
        </form>
      </div>
    </div>

    <!-- Secret Display Modal -->
    <div
      v-if="showSecretModal"
      class="fixed inset-0 bg-black/50 flex items-center justify-center z-50"
    >
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-md">
        <h3 class="text-lg font-semibold mb-2">
          {{ $t('admin.applications.secretTitle') }}
        </h3>
        <p class="text-sm text-error-600 mb-4">
          {{ $t('admin.applications.secretWarning') }}
        </p>
        <div class="bg-neutral-100 p-3 rounded-md font-mono text-sm break-all select-all">
          {{ newClientSecret }}
        </div>
        <div class="flex justify-end mt-4">
          <button
            class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm"
            @click="showSecretModal = false; newClientSecret = ''"
          >
            {{ $t('common.done') }}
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
