<script setup lang="ts">
import { ref, onMounted, computed } from 'vue'
import { useI18n } from 'vue-i18n'
import axios from 'axios'
import AppConfirmDialog from '../../components/ui/AppConfirmDialog.vue'
import { normalizeError, type NormalizedError } from '../../services/errorAdapter'
import { getErrorMessage } from '../../services/messages'

// P1-2 (#278): email-template management. List (key x locale), edit
// (subject / body_html / body_text with the save-time content policy
// enforced server-side), test-send to a whitelisted recipient, and
// #578: revert an override to the built-in default (DELETE).
const { t } = useI18n()

interface TemplateRow {
  template_key: string
  locale: string
  subject: string
  body_html: string
  body_text: string
  updated_at: string
}

const templates = ref<TemplateRow[]>([])
const loading = ref(true)
const unavailableInMemoryMode = ref(false)
const showEditModal = ref(false)
const saving = ref(false)
const successMessage = ref('')
const errorMessage = ref<NormalizedError | string | null>(null)
const errorText = computed(() => {
  const e = errorMessage.value
  if (!e) return ''
  return typeof e === 'string' ? e : getErrorMessage(e.code)
})

const editing = ref<TemplateRow | null>(null)
const editForm = ref({ subject: '', body_html: '', body_text: '' })
const testTo = ref('')

function showSuccess(msg: string) {
  successMessage.value = msg
  errorMessage.value = null
  setTimeout(() => { successMessage.value = '' }, 3000)
}
function showError(msg: NormalizedError | string) {
  errorMessage.value = msg
  successMessage.value = ''
  setTimeout(() => { errorMessage.value = null }, 5000)
}

async function fetchTemplates() {
  loading.value = true
  unavailableInMemoryMode.value = false
  try {
    const resp = await axios.get('/api/admin/email-templates')
    templates.value = resp.data.templates ?? []
  } catch (e: unknown) {
    const status = (e as { response?: { status?: number } })?.response?.status
    if (status === 404) {
      templates.value = []
      unavailableInMemoryMode.value = true
    } else {
      showError(normalizeError(e))
    }
  } finally {
    loading.value = false
  }
}

function openEdit(row: TemplateRow) {
  editing.value = row
  editForm.value = {
    subject: row.subject,
    body_html: row.body_html,
    body_text: row.body_text,
  }
  showEditModal.value = true
}

async function saveTemplate() {
  if (!editing.value) return
  saving.value = true
  try {
    await axios.put(
      `/api/admin/email-templates/${encodeURIComponent(editing.value.template_key)}/${encodeURIComponent(editing.value.locale)}`,
      editForm.value,
    )
    showEditModal.value = false
    showSuccess(t('admin.emailTemplates.saved'))
    await fetchTemplates()
  } catch (e) {
    // Content-policy / quota rejections surface the catalog message.
    showError(normalizeError(e))
  } finally {
    saving.value = false
  }
}

async function testSend(row: TemplateRow) {
  if (!testTo.value) {
    showError(t('admin.emailTemplates.testRecipientRequired'))
    return
  }
  try {
    const resp = await axios.post(
      `/api/admin/email-templates/${encodeURIComponent(row.template_key)}/${encodeURIComponent(row.locale)}/test-send`,
      { to: testTo.value },
    )
    showSuccess(t('admin.emailTemplates.testSent', { subject: resp.data.subject ?? row.subject }))
  } catch (e) {
    showError(normalizeError(e))
  }
}

// #578: revert an override to the built-in default. Inline confirm modal
// (NOT native confirm() — that needed page.on('dialog') shims in the e2e
// suite), same pattern as ScopesPage.
const confirmOpen = ref(false)
const confirmMessage = ref('')
const confirmTarget = ref<TemplateRow | null>(null)
function askRevert(row: TemplateRow) {
  confirmTarget.value = row
  confirmMessage.value = t('admin.emailTemplates.revertConfirm', {
    key: row.template_key,
    locale: row.locale,
  })
  confirmOpen.value = true
}
async function runRevert() {
  const row = confirmTarget.value
  confirmOpen.value = false
  confirmTarget.value = null
  if (!row) return
  try {
    await axios.delete(
      `/api/admin/email-templates/${encodeURIComponent(row.template_key)}/${encodeURIComponent(row.locale)}`,
    )
    showSuccess(t('admin.emailTemplates.reverted'))
    await fetchTemplates()
  } catch (e) {
    showError(normalizeError(e))
  }
}

onMounted(fetchTemplates)

// Raw updated_at strings ("2026-12-07 02:53:35.772453") overflow the column;
// render them locale-formatted like the audit-log page does.
function formatUpdatedAt(ts: string): string {
  try {
    return new Date(ts).toLocaleString()
  } catch {
    return ts
  }
}
</script>

<template>
  <!-- This page previously used DaisyUI component classes (table-zebra, btn,
       input-bordered, modal-box…), but the admin console has no DaisyUI —
       only the Tailwind design tokens — so everything rendered unstyled.
       Rewritten with the same utilities as the other admin pages. -->
  <div>
    <h2 class="text-2xl font-bold text-neutral-900">
      {{ t('admin.emailTemplates.title') }}
    </h2>
    <p class="text-sm text-neutral-500 mt-1 mb-6">
      {{ t('admin.emailTemplates.subtitle') }}
    </p>

    <div
      v-if="successMessage"
      class="mb-4 p-3 bg-success-50 border border-success-200 text-success-700 rounded-md text-sm"
    >
      {{ successMessage }}
    </div>
    <div
      v-if="unavailableInMemoryMode"
      class="mb-4 p-4 bg-info-50 border border-info-200 text-info-800 rounded-md text-sm"
    >
      {{ t('admin.emailTemplates.empty') }}
    </div>
    <div
      v-if="errorText"
      class="mb-4 p-3 bg-error-50 border border-error-200 text-error-700 rounded-md text-sm"
    >
      {{ errorText }}
    </div>

    <div class="flex items-center gap-3 mb-4">
      <input
        v-model="testTo"
        type="email"
        class="w-72 border border-neutral-300 rounded-md px-3 py-2 text-sm focus:ring-brand-500 focus:border-brand-500"
        :placeholder="t('admin.emailTemplates.testRecipientPlaceholder')"
      >
      <span class="text-xs text-neutral-500">{{ t('admin.emailTemplates.testRecipientHint') }}</span>
    </div>

    <div
      v-if="loading"
      class="text-center py-12 text-neutral-500"
    >
      {{ t('common.loading') }}
    </div>

    <div
      v-else
      class="bg-surface shadow rounded-lg overflow-hidden"
    >
      <div class="overflow-x-auto">
        <table class="min-w-full divide-y divide-neutral-200">
          <thead class="bg-neutral-50">
            <tr>
              <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
                {{ t('admin.emailTemplates.key') }}
              </th>
              <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
                {{ t('admin.emailTemplates.locale') }}
              </th>
              <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
                {{ t('admin.emailTemplates.subject') }}
              </th>
              <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
                {{ t('admin.emailTemplates.updatedAt') }}
              </th>
              <th class="px-6 py-3 text-left text-xs font-medium text-neutral-500 uppercase">
                {{ t('common.actions') }}
              </th>
            </tr>
          </thead>
          <tbody class="bg-surface divide-y divide-neutral-200">
            <tr
              v-for="row in templates"
              :key="`${row.template_key}/${row.locale}`"
              class="hover:bg-neutral-50"
            >
              <td class="px-6 py-3">
                <span class="text-sm font-medium text-neutral-900 font-mono">{{ row.template_key }}</span>
              </td>
              <td class="px-6 py-3 text-sm text-neutral-500 whitespace-nowrap">
                {{ row.locale }}
              </td>
              <td
                class="px-6 py-3 text-sm text-neutral-500 max-w-[20rem] truncate"
                :title="row.subject"
              >
                {{ row.subject }}
              </td>
              <td class="px-6 py-3 text-sm text-neutral-500 whitespace-nowrap">
                {{ formatUpdatedAt(row.updated_at) }}
              </td>
              <td class="px-6 py-3 text-sm space-x-3 whitespace-nowrap">
                <button
                  class="text-brand-600 hover:text-brand-900 transition-colors"
                  @click="openEdit(row)"
                >
                  {{ t('common.edit') }}
                </button>
                <button
                  class="text-brand-600 hover:text-brand-900 transition-colors"
                  @click="testSend(row)"
                >
                  {{ t('admin.emailTemplates.testSend') }}
                </button>
                <button
                  class="text-error-600 hover:text-error-900 transition-colors"
                  @click="askRevert(row)"
                >
                  {{ t('admin.emailTemplates.revert') }}
                </button>
              </td>
            </tr>
            <tr v-if="templates.length === 0">
              <td
                colspan="5"
                class="px-6 py-12 text-center text-neutral-500"
              >
                {{ t('admin.emailTemplates.empty') }}
              </td>
            </tr>
          </tbody>
        </table>
      </div>
    </div>

    <!-- Edit modal -->
    <div
      v-if="showEditModal"
      class="fixed inset-0 bg-black/50 flex items-center justify-center z-50"
      @click.self="showEditModal = false"
    >
      <div class="bg-surface rounded-lg shadow-xl p-6 w-full max-w-3xl max-h-[85vh] overflow-y-auto">
        <h3 class="text-lg font-semibold mb-4">
          {{ t('admin.emailTemplates.editTitle', { key: editing?.template_key ?? '', locale: editing?.locale ?? '' }) }}
        </h3>
        <div class="space-y-4">
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.emailTemplates.subject') }}</label>
            <input
              v-model="editForm.subject"
              type="text"
              class="w-full border border-neutral-300 rounded-md px-3 py-2 text-sm focus:ring-brand-500 focus:border-brand-500"
            >
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-1">HTML</label>
            <textarea
              v-model="editForm.body_html"
              rows="10"
              class="w-full border border-neutral-300 rounded-md px-3 py-2 text-xs font-mono focus:ring-brand-500 focus:border-brand-500"
            />
          </div>
          <div>
            <label class="block text-sm font-medium text-neutral-700 mb-1">{{ t('admin.emailTemplates.plainText') }}</label>
            <textarea
              v-model="editForm.body_text"
              rows="6"
              class="w-full border border-neutral-300 rounded-md px-3 py-2 text-xs font-mono focus:ring-brand-500 focus:border-brand-500"
            />
          </div>
        </div>
        <p class="mt-3 text-xs text-neutral-500">
          {{ t('admin.emailTemplates.policyHint') }}
        </p>
        <div class="mt-6 flex justify-end space-x-3">
          <button
            class="px-4 py-2 border border-neutral-300 rounded-md text-sm text-neutral-700 hover:bg-neutral-50"
            @click="showEditModal = false"
          >
            {{ t('common.cancel') }}
          </button>
          <button
            :disabled="saving"
            class="px-4 py-2 bg-brand-600 text-white rounded-md text-sm hover:bg-brand-700 disabled:opacity-50"
            @click="saveTemplate"
          >
            {{ saving ? t('common.saving') : t('common.save') }}
          </button>
        </div>
      </div>
    </div>

    <!-- #578 revert-to-default confirm -->
    <AppConfirmDialog
      :open="confirmOpen"
      :message="confirmMessage"
      danger
      @confirm="runRevert"
      @cancel="confirmOpen = false"
    />
  </div>
</template>
