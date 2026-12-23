<script setup lang="ts">
import { ref, onMounted, computed } from 'vue'
import { useI18n } from 'vue-i18n'
import axios from 'axios'
import { normalizeError, type NormalizedError } from '../../services/errorAdapter'
import { getErrorMessage } from '../../services/messages'
import AppConfirmDialog from '../../components/ui/AppConfirmDialog.vue'

const { t } = useI18n()

interface PolicyRow {
  id: number
  actor_client_id: string
  allowed_subject_audiences: string[]
  allowed_target_resources: string[]
  allowed_scopes: string[]
  max_ttl_seconds: number
  delegation_mode: string
  enabled: boolean
  description?: string
}

const policies = ref<PolicyRow[]>([])
const loading = ref(true)
const saving = ref(false)
const showModal = ref(false)
const editingId = ref<number | null>(null)
const successMessage = ref('')
const errorMessage = ref<NormalizedError | string | null>(null)
const errorText = computed(() => {
  const e = errorMessage.value
  if (!e) return ''
  return typeof e === 'string' ? e : getErrorMessage(e.code)
})

const form = ref({
  actor_client_id: '',
  allowed_subject_audiences: '',
  allowed_target_resources: '',
  allowed_scopes: '',
  max_ttl_seconds: 300,
  delegation_mode: 'delegation',
  enabled: true,
  description: '',
})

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

async function fetchPolicies() {
  loading.value = true
  try {
    const resp = await axios.get('/api/admin/delegation-policies')
    policies.value = resp.data.policies || []
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    loading.value = false
  }
}

function splitList(val: string): string[] {
  return val.split(/[\s,]+/).map((s) => s.trim()).filter(Boolean)
}

function openCreate() {
  editingId.value = null
  form.value = {
    actor_client_id: '',
    allowed_subject_audiences: '',
    allowed_target_resources: '',
    allowed_scopes: '',
    max_ttl_seconds: 300,
    delegation_mode: 'delegation',
    enabled: true,
    description: '',
  }
  showModal.value = true
}

function openEdit(p: PolicyRow) {
  editingId.value = p.id
  form.value = {
    actor_client_id: p.actor_client_id,
    allowed_subject_audiences: (p.allowed_subject_audiences || []).join(', '),
    allowed_target_resources: (p.allowed_target_resources || []).join(', '),
    allowed_scopes: (p.allowed_scopes || []).join(', '),
    max_ttl_seconds: p.max_ttl_seconds || 300,
    delegation_mode: p.delegation_mode || 'delegation',
    enabled: p.enabled,
    description: p.description || '',
  }
  showModal.value = true
}

async function savePolicy() {
  if (!form.value.actor_client_id.trim()) return
  saving.value = true
  try {
    const payload = {
      actor_client_id: form.value.actor_client_id.trim(),
      allowed_subject_audiences: splitList(form.value.allowed_subject_audiences),
      allowed_target_resources: splitList(form.value.allowed_target_resources),
      allowed_scopes: splitList(form.value.allowed_scopes),
      max_ttl_seconds: Number(form.value.max_ttl_seconds) || 300,
      delegation_mode: form.value.delegation_mode,
      enabled: form.value.enabled,
      description: form.value.description.trim(),
    }
    if (editingId.value === null) {
      await axios.post('/api/admin/delegation-policies', payload, {
        headers: { 'Content-Type': 'application/json' },
      })
      showSuccess(t('admin.delegation.created'))
    } else {
      await axios.put(`/api/admin/delegation-policies/${editingId.value}`, payload, {
        headers: { 'Content-Type': 'application/json' },
      })
      showSuccess(t('admin.delegation.updated'))
    }
    showModal.value = false
    await fetchPolicies()
  } catch (e: unknown) {
    showError(normalizeError(e))
  } finally {
    saving.value = false
  }
}

function deletePolicy(p: PolicyRow) {
  askConfirm(t('admin.delegation.deleteConfirm', { actor: p.actor_client_id }), async () => {
    try {
      await axios.delete(`/api/admin/delegation-policies/${p.id}`)
      showSuccess(t('admin.delegation.deleted'))
      await fetchPolicies()
    } catch (e: unknown) {
      showError(normalizeError(e))
    }
  })
}

onMounted(fetchPolicies)
</script>

<template>
  <div>
    <div class="flex justify-between items-center mb-6">
      <div>
        <h2 class="text-2xl font-bold text-neutral-900">{{ t('admin.delegation.title') }}</h2>
        <p class="text-sm text-neutral-500 mt-1">{{ t('admin.delegation.subtitle') }}</p>
      </div>
      <button
        class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700"
        data-testid="delegation-create-button"
        @click="openCreate"
      >
        {{ t('admin.delegation.create') }}
      </button>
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
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.delegation.actorClient') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.delegation.targetResources') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.delegation.allowedScopes') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('admin.delegation.maxTtl') }}</th>
            <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">{{ t('common.actions') }}</th>
          </tr>
        </thead>
        <tbody class="divide-y divide-neutral-200">
          <tr v-for="p in policies" :key="p.id" class="hover:bg-neutral-50">
            <td class="px-6 py-3 text-sm">
              <div class="font-mono text-neutral-900">{{ p.actor_client_id }}</div>
              <div v-if="p.description" class="text-xs text-neutral-500">{{ p.description }}</div>
            </td>
            <td class="px-6 py-3 text-xs font-mono text-neutral-700">{{ (p.allowed_target_resources || []).join(', ') || '—' }}</td>
            <td class="px-6 py-3 text-xs font-mono text-neutral-700">{{ (p.allowed_scopes || []).join(', ') || '—' }}</td>
            <td class="px-6 py-3 text-sm text-neutral-700">{{ p.max_ttl_seconds }}s</td>
            <td class="px-6 py-3 text-sm space-x-3 whitespace-nowrap">
              <button class="text-brand-600 hover:text-brand-900" @click="openEdit(p)">{{ t('common.edit') }}</button>
              <button class="text-error-600 hover:text-error-800" @click="deletePolicy(p)">{{ t('common.delete') }}</button>
            </td>
          </tr>
          <tr v-if="policies.length === 0">
            <td colspan="5" class="px-6 py-10 text-center text-neutral-500">{{ t('admin.delegation.empty') }}</td>
          </tr>
        </tbody>
      </table>
    </div>

    <div v-if="showModal" class="fixed inset-0 bg-black/50 flex items-center justify-center z-50">
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-lg space-y-4">
        <h3 class="text-lg font-semibold text-neutral-900">
          {{ editingId === null ? t('admin.delegation.create') : t('admin.delegation.edit') }}
        </h3>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.delegation.actorClient') }}</label>
          <input v-model="form.actor_client_id" type="text" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm font-mono">
        </div>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.delegation.subjectAudiences') }}</label>
          <input v-model="form.allowed_subject_audiences" type="text" placeholder="https://api-a.example.com" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm font-mono">
        </div>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.delegation.targetResources') }}</label>
          <input v-model="form.allowed_target_resources" type="text" placeholder="https://api-b.example.com" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm font-mono">
        </div>
        <div>
          <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.delegation.allowedScopes') }}</label>
          <input v-model="form.allowed_scopes" type="text" placeholder="openid profile" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm font-mono">
        </div>
        <div class="grid grid-cols-2 gap-3">
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.delegation.maxTtl') }}</label>
            <input v-model.number="form.max_ttl_seconds" type="number" min="30" max="86400" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm">
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('common.description') }}</label>
            <input v-model="form.description" type="text" class="w-full px-3 py-2 border border-neutral-300 rounded-md text-sm">
          </div>
        </div>
        <label class="flex items-center gap-2 text-sm text-neutral-700">
          <input v-model="form.enabled" type="checkbox" class="rounded border-neutral-300 text-brand-600">
          {{ t('admin.delegation.enabled') }}
        </label>
        <div class="flex justify-end gap-2 pt-2">
          <button class="px-4 py-2 border border-neutral-300 rounded-md text-sm" @click="showModal = false">
            {{ t('common.cancel') }}
          </button>
          <button
            :disabled="saving"
            class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            @click="savePolicy"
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
