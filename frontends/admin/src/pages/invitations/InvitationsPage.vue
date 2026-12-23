<script setup lang="ts">
import { ref, onMounted, computed } from 'vue'
import { useI18n } from 'vue-i18n'
import axios from 'axios'
import { normalizeError, type NormalizedError } from '../../services/errorAdapter'
import { getErrorMessage } from '../../services/messages'
import AppConfirmDialog from '../../components/ui/AppConfirmDialog.vue'

const { t } = useI18n()

interface InvitationRow {
  id: number
  email?: string
  max_uses: number
  used_count: number
  expires_at: string
  revoked: boolean
  created_at?: string
}

const invitations = ref<InvitationRow[]>([])
const loading = ref(true)
const saving = ref(false)
const showCreateModal = ref(false)
const createdCode = ref('')
const successMessage = ref('')
const errorMessage = ref<NormalizedError | string | null>(null)
const errorText = computed(() => {
  const e = errorMessage.value
  if (!e) return ''
  return typeof e === 'string' ? e : getErrorMessage(e.code)
})

const form = ref({ email: '', max_uses: 1, expires_in_hours: 48 })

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

function showSuccess(msg: string) {
  successMessage.value = msg
  errorMessage.value = null
  setTimeout(() => { successMessage.value = '' }, 4000)
}
function showError(msg: NormalizedError | string) {
  errorMessage.value = msg
  successMessage.value = ''
  setTimeout(() => { errorMessage.value = null }, 5000)
}

async function fetchInvitations() {
  loading.value = true
  try {
    const resp = await axios.get('/api/admin/registration-invitations')
    invitations.value = resp.data.invitations || []
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    loading.value = false
  }
}

async function createInvitation() {
  saving.value = true
  try {
    const payload: Record<string, unknown> = {
      max_uses: Number(form.value.max_uses) || 1,
      expires_in_hours: Number(form.value.expires_in_hours) || 48,
    }
    if (form.value.email.trim()) payload.email = form.value.email.trim()
    const resp = await axios.post('/api/admin/registration-invitations', payload, {
      headers: { 'Content-Type': 'application/json' },
    })
    createdCode.value = resp.data.code || ''
    showCreateModal.value = false
    form.value = { email: '', max_uses: 1, expires_in_hours: 48 }
    showSuccess(t('admin.invitations.created'))
    await fetchInvitations()
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    saving.value = false
  }
}

function revokeInvitation(row: InvitationRow) {
  askConfirm(t('admin.invitations.revokeConfirm', { id: row.id }), async () => {
    try {
      await axios.delete(`/api/admin/registration-invitations/${row.id}`)
      showSuccess(t('admin.invitations.revoked'))
      await fetchInvitations()
    } catch (e: unknown) {
      showError(normalizeError(e))
    }
  })
}

async function copyCode() {
  if (!createdCode.value) return
  try {
    await navigator.clipboard.writeText(createdCode.value)
    showSuccess(t('common.copied'))
  } catch { /* ignore */ }
}

onMounted(fetchInvitations)
</script>

<template>
  <div>
    <div class="flex justify-between items-center mb-6">
      <div>
        <h2 class="text-2xl font-bold text-neutral-900">{{ t('admin.invitations.title') }}</h2>
        <p class="text-sm text-neutral-500 mt-1">{{ t('admin.invitations.subtitle') }}</p>
      </div>
      <button
        class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700"
        data-testid="invitations-create-button"
        @click="showCreateModal = true"
      >
        {{ t('admin.invitations.create') }}
      </button>
    </div>

    <div
      v-if="createdCode"
      class="mb-4 p-4 bg-warning-50 border border-warning-200 rounded-md text-sm space-y-2"
    >
      <p class="font-medium text-warning-900">{{ t('admin.invitations.onceWarning') }}</p>
      <div class="flex items-center gap-2">
        <code class="px-2 py-1 bg-surface border border-neutral-200 rounded font-mono text-xs break-all">{{ createdCode }}</code>
        <button
          class="px-3 py-1 bg-brand-600 text-white rounded text-xs hover:bg-brand-700"
          @click="copyCode"
        >
          {{ t('common.copy') }}
        </button>
        <button
          class="px-2 py-1 text-neutral-600 text-xs hover:text-neutral-900"
          @click="createdCode = ''"
        >
          {{ t('common.done') }}
        </button>
      </div>
    </div>

    <div v-if="successMessage" class="mb-4 p-3 bg-success-50 border border-success-200 text-success-700 rounded-md text-sm">
      {{ successMessage }}
    </div>
    <div v-if="errorText" class="mb-4 p-3 bg-error-50 border border-error-200 text-error-700 rounded-md text-sm">
      {{ errorText }}
    </div>

    <div v-if="loading" class="text-center py-12 text-neutral-500">{{ t('common.loading') }}</div>

    <div v-else class="bg-surface shadow rounded-lg overflow-hidden">
      <table class="min-w-full divide-y divide-neutral-200">
        <thead class="bg-neutral-50">
          <tr>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">ID</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.invitations.boundEmail') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.invitations.uses') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.invitations.expiresAt') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.invitations.status') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('common.actions') }}</th>
          </tr>
        </thead>
        <tbody class="divide-y divide-neutral-200">
          <tr v-for="inv in invitations" :key="inv.id" class="hover:bg-neutral-50">
            <td class="px-6 py-3 text-sm font-mono text-neutral-900">#{{ inv.id }}</td>
            <td class="px-6 py-3 text-sm text-neutral-700">{{ inv.email || '—' }}</td>
            <td class="px-6 py-3 text-sm text-neutral-700">{{ inv.used_count }} / {{ inv.max_uses }}</td>
            <td class="px-6 py-3 text-sm text-neutral-500">{{ inv.expires_at }}</td>
            <td class="px-6 py-3 text-sm">
              <span
                class="px-2 py-0.5 text-xs rounded-full"
                :class="inv.revoked ? 'bg-neutral-100 text-neutral-600' : 'bg-success-100 text-success-800'"
              >
                {{ inv.revoked ? t('admin.invitations.revokedBadge') : t('admin.invitations.activeBadge') }}
              </span>
            </td>
            <td class="px-6 py-3 text-sm">
              <button
                v-if="!inv.revoked"
                class="text-error-600 hover:text-error-800"
                @click="revokeInvitation(inv)"
              >
                {{ t('admin.invitations.revoke') }}
              </button>
            </td>
          </tr>
          <tr v-if="invitations.length === 0">
            <td colspan="6" class="px-6 py-10 text-center text-neutral-500">{{ t('admin.invitations.empty') }}</td>
          </tr>
        </tbody>
      </table>
    </div>

    <div v-if="showCreateModal" class="fixed inset-0 bg-black/50 flex items-center justify-center z-50">
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-md space-y-4">
        <h3 class="text-lg font-semibold text-neutral-900">{{ t('admin.invitations.create') }}</h3>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.invitations.boundEmail') }}</label>
          <input
            v-model="form.email"
            type="email"
            :placeholder="t('admin.invitations.emailPlaceholder')"
            class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm"
          >
        </div>
        <div class="grid grid-cols-2 gap-3">
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.invitations.maxUses') }}</label>
            <input v-model.number="form.max_uses" type="number" min="1" max="1000" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm">
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.invitations.expiresInHours') }}</label>
            <input v-model.number="form.expires_in_hours" type="number" min="1" max="8760" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm">
          </div>
        </div>
        <div class="flex justify-end gap-2 pt-2">
          <button class="px-4 py-2 border border-neutral-300 rounded-md text-sm" @click="showCreateModal = false">
            {{ t('common.cancel') }}
          </button>
          <button
            :disabled="saving"
            class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            @click="createInvitation"
          >
            {{ saving ? t('common.creating') : t('common.create') }}
          </button>
        </div>
      </div>
    </div>

    <AppConfirmDialog
      :open="confirmOpen"
      :message="confirmMessage"
      @confirm="runConfirm"
      @cancel="confirmOpen = false"
    />
  </div>
</template>
