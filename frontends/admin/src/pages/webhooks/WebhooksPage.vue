<script setup lang="ts">
import { ref, onMounted, computed } from 'vue'
import { useI18n } from 'vue-i18n'
import axios from 'axios'
import { normalizeError, type NormalizedError } from '../../services/errorAdapter'
import { getErrorMessage } from '../../services/messages'
import AppConfirmDialog from '../../components/ui/AppConfirmDialog.vue'

const { t } = useI18n()

interface WebhookRow {
  id: number
  endpoint_url: string
  events: string[]
  description?: string
  enabled: boolean
  updated_at?: string
}

const webhooks = ref<WebhookRow[]>([])
const loading = ref(true)
const saving = ref(false)
const showModal = ref(false)
const editingId = ref<number | null>(null)
const revealedSecret = ref('')
const successMessage = ref('')
const errorMessage = ref<NormalizedError | string | null>(null)
const errorText = computed(() => {
  const e = errorMessage.value
  if (!e) return ''
  return typeof e === 'string' ? e : getErrorMessage(e.code)
})

const form = ref({ endpoint_url: '', eventsText: '', description: '', enabled: true })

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

async function fetchWebhooks() {
  loading.value = true
  try {
    const resp = await axios.get('/api/admin/webhooks')
    webhooks.value = resp.data.webhooks || []
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    loading.value = false
  }
}

function openCreate() {
  editingId.value = null
  form.value = { endpoint_url: '', eventsText: '', description: '', enabled: true }
  showModal.value = true
}

function openEdit(row: WebhookRow) {
  editingId.value = row.id
  form.value = {
    endpoint_url: row.endpoint_url,
    eventsText: (row.events || []).join(', '),
    description: row.description || '',
    enabled: row.enabled,
  }
  showModal.value = true
}

async function saveWebhook() {
  if (!form.value.endpoint_url.trim()) return
  saving.value = true
  try {
    const events = form.value.eventsText
      .split(/[\s,]+/)
      .map((s) => s.trim())
      .filter(Boolean)
    const payload = {
      endpoint_url: form.value.endpoint_url.trim(),
      events,
      description: form.value.description.trim(),
      enabled: form.value.enabled,
    }
    if (editingId.value === null) {
      const resp = await axios.post('/api/admin/webhooks', payload, {
        headers: { 'Content-Type': 'application/json' },
      })
      revealedSecret.value = resp.data.secret || ''
      showSuccess(t('admin.webhooks.created'))
    } else {
      await axios.put(`/api/admin/webhooks/${editingId.value}`, payload, {
        headers: { 'Content-Type': 'application/json' },
      })
      showSuccess(t('admin.webhooks.updated'))
    }
    showModal.value = false
    await fetchWebhooks()
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    saving.value = false
  }
}

function rotateSecret(row: WebhookRow) {
  askConfirm(t('admin.webhooks.rotateConfirm', { url: row.endpoint_url }), async () => {
    try {
      const resp = await axios.post(`/api/admin/webhooks/${row.id}/rotate-secret`)
      revealedSecret.value = resp.data.secret || ''
      showSuccess(t('admin.webhooks.rotated'))
    } catch (e: unknown) {
      showError(normalizeError(e))
    }
  })
}

function deleteWebhook(row: WebhookRow) {
  askConfirm(t('admin.webhooks.deleteConfirm', { url: row.endpoint_url }), async () => {
    try {
      await axios.delete(`/api/admin/webhooks/${row.id}`)
      showSuccess(t('admin.webhooks.deleted'))
      await fetchWebhooks()
    } catch (e: unknown) {
      showError(normalizeError(e))
    }
  })
}

async function copySecret() {
  if (!revealedSecret.value) return
  try {
    await navigator.clipboard.writeText(revealedSecret.value)
    showSuccess(t('common.copied'))
  } catch { /* ignore */ }
}

onMounted(fetchWebhooks)
</script>

<template>
  <div>
    <div class="flex justify-between items-center mb-6">
      <div>
        <h2 class="text-2xl font-bold text-neutral-900">{{ t('admin.webhooks.title') }}</h2>
        <p class="text-sm text-neutral-500 mt-1">{{ t('admin.webhooks.subtitle') }}</p>
      </div>
      <button
        class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700"
        data-testid="webhooks-create-button"
        @click="openCreate"
      >
        {{ t('admin.webhooks.create') }}
      </button>
    </div>

    <div
      v-if="revealedSecret"
      class="mb-4 p-4 bg-warning-50 border border-warning-200 rounded-md text-sm space-y-2"
    >
      <p class="font-medium text-warning-900">{{ t('admin.webhooks.secretOnceWarning') }}</p>
      <div class="flex items-center gap-2">
        <code class="px-2 py-1 bg-surface border border-neutral-200 rounded font-mono text-xs break-all">{{ revealedSecret }}</code>
        <button class="px-3 py-1 bg-brand-600 text-white rounded text-xs hover:bg-brand-700" @click="copySecret">
          {{ t('common.copy') }}
        </button>
        <button class="px-2 py-1 text-neutral-600 text-xs hover:text-neutral-900" @click="revealedSecret = ''">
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
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.webhooks.endpointUrl') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.webhooks.events') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.webhooks.status') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('common.actions') }}</th>
          </tr>
        </thead>
        <tbody class="divide-y divide-neutral-200">
          <tr v-for="wh in webhooks" :key="wh.id" class="hover:bg-neutral-50">
            <td class="px-6 py-3 text-sm">
              <div class="font-mono text-neutral-900 break-all">{{ wh.endpoint_url }}</div>
              <div v-if="wh.description" class="text-xs text-neutral-500">{{ wh.description }}</div>
            </td>
            <td class="px-6 py-3 text-xs text-neutral-700 font-mono">
              {{ wh.events && wh.events.length > 0 ? wh.events.join(', ') : t('admin.webhooks.allEvents') }}
            </td>
            <td class="px-6 py-3 text-sm">
              <span
                class="px-2 py-0.5 text-xs rounded-full"
                :class="wh.enabled ? 'bg-success-100 text-success-800' : 'bg-neutral-100 text-neutral-600'"
              >
                {{ wh.enabled ? t('admin.webhooks.enabledBadge') : t('admin.webhooks.disabledBadge') }}
              </span>
            </td>
            <td class="px-6 py-3 text-sm space-x-3 whitespace-nowrap">
              <button class="text-brand-600 hover:text-brand-900" @click="openEdit(wh)">{{ t('common.edit') }}</button>
              <button class="text-warning-700 hover:text-warning-900" @click="rotateSecret(wh)">{{ t('admin.webhooks.rotateSecret') }}</button>
              <button class="text-error-600 hover:text-error-800" @click="deleteWebhook(wh)">{{ t('common.delete') }}</button>
            </td>
          </tr>
          <tr v-if="webhooks.length === 0">
            <td colspan="4" class="px-6 py-10 text-center text-neutral-500">{{ t('admin.webhooks.empty') }}</td>
          </tr>
        </tbody>
      </table>
    </div>

    <div v-if="showModal" class="fixed inset-0 bg-black/50 flex items-center justify-center z-50">
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-lg space-y-4">
        <h3 class="text-lg font-semibold text-neutral-900">
          {{ editingId === null ? t('admin.webhooks.create') : t('admin.webhooks.edit') }}
        </h3>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.webhooks.endpointUrl') }}</label>
          <input
            v-model="form.endpoint_url"
            type="url"
            placeholder="https://hooks.example.com/fulla"
            class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm font-mono"
          >
        </div>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.webhooks.eventsLabel') }}</label>
          <input
            v-model="form.eventsText"
            type="text"
            :placeholder="t('admin.webhooks.eventsPlaceholder')"
            class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm font-mono"
          >
        </div>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('common.description') }}</label>
          <input v-model="form.description" type="text" maxlength="256" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm">
        </div>
        <label class="flex items-center gap-2 text-sm text-neutral-700">
          <input v-model="form.enabled" type="checkbox" class="rounded border-neutral-300 text-brand-600">
          {{ t('admin.webhooks.enabledBadge') }}
        </label>
        <div class="flex justify-end gap-2 pt-2">
          <button class="px-4 py-2 border border-neutral-300 rounded-md text-sm" @click="showModal = false">
            {{ t('common.cancel') }}
          </button>
          <button
            :disabled="saving"
            class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            @click="saveWebhook"
          >
            {{ saving ? t('common.saving') : t('common.save') }}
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
