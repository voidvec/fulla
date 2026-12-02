<script setup lang="ts">
import { ref, computed, onMounted } from 'vue'
import { useI18n } from 'vue-i18n'
import axios from 'axios'
import { normalizeError, type NormalizedError } from '../../services/errorAdapter'
import { getErrorMessage } from '../../services/messages'
import AppAlert from '../../components/ui/AppAlert.vue'
import AppButton from '../../components/ui/AppButton.vue'
import AppInput from '../../components/ui/AppInput.vue'
import { passwordStrength } from '../../utils/passwordStrength'

const { t } = useI18n()
const username = ref('')
const email = ref('')
const password = ref('')
const confirmPassword = ref('')
// P2-5c: invite-only registration. The form learns the deployment's mode
// from the public discovery endpoint (GET /api/register/info) and shows the
// invite-code field only when the gate is on; open deployments keep the
// exact pre-P2-5c form.
const inviteOnly = ref(false)
const inviteCode = ref('')
// #158: catalog-backed errors are stored as NormalizedError and resolved at
// render time (errorText) so switching locale re-translates text on screen;
// plain strings (chrome copy via t()) keep snapshot semantics.
const error = ref<NormalizedError | string | null>(null)
const errorText = computed(() => {
  const e = error.value
  if (!e) return ''
  return typeof e === 'string' ? e : getErrorMessage(e.code)
})
const loading = ref(false)
const success = ref(false)

// Password strength meter (mockup 17): 4 segments, error -> warning ->
// success progression. Scoring lives in utils/passwordStrength.ts (unit
// tested; the scale reaches 4 so every segment can light).
const strength = computed(() => passwordStrength(password.value))

// P2-5c: the deployment's registration mode arrives from the public
// discovery endpoint; a failure leaves the form in the (default) open mode.
onMounted(async () => {
  try {
    const resp = await axios.get('/api/register/info')
    inviteOnly.value = resp.data?.invite_only === true
  } catch {
    inviteOnly.value = false
  }
})

// Mirror of the backend USERNAME_PATTERN
// (libs/drogon/include/fulla/drogon/validation/Rule.h) — validate locally so
// the user learns about an illegal character BEFORE the 400 round trip, which
// (in Production_Mode) answers with only the generic "Invalid input".
const USERNAME_PATTERN = /^[a-zA-Z0-9_]{1,100}$/

async function handleRegister() {
  error.value = null
  if (password.value !== confirmPassword.value) {
    error.value = t('common.passwordsDoNotMatch')
    return
  }
  if (password.value.length < 8) {
    error.value = t('common.passwordMinLength')
    return
  }
  // Optional field: empty means "generate for me" server-side; a non-empty
  // value must match the backend charset rule.
  if (username.value && !USERNAME_PATTERN.test(username.value)) {
    error.value = t('auth.register.usernamePatternError')
    return
  }
  if (inviteOnly.value && !inviteCode.value) {
    error.value = t('auth.register.inviteCodeRequired')
    return
  }
  loading.value = true
  try {
    const fields: Record<string, string> = {
      username: username.value,
      password: password.value,
      email: email.value,
    }
    if (inviteOnly.value) fields.invite_code = inviteCode.value
    await axios.post('/api/register', new URLSearchParams(fields))
    // Stay on this page and tell the user to verify their email first — the
    // login leg rejects unverified accounts, so an auto-redirect used to land
    // them on a form that could only fail.
    success.value = true
  } catch (e: unknown) {
    error.value = normalizeError(e)
  } finally {
    loading.value = false
  }
}
</script>

<template>
  <div>
    <div class="mb-8">
      <h1 class="font-display text-2xl font-bold text-neutral-900 tracking-tight">
        {{ $t('auth.register.title') }}
      </h1>
      <p class="mt-2 text-sm text-neutral-500">
        {{ $t('auth.register.subtitle') }}
      </p>
    </div>

    <div
      v-if="success"
      class="text-center space-y-4 py-4"
    >
      <div class="w-16 h-16 bg-success-100 rounded-card flex items-center justify-center mx-auto">
        <svg
          class="w-8 h-8 text-success-600"
          viewBox="0 0 20 20"
          fill="currentColor"
          aria-hidden="true"
        >
          <path fill-rule="evenodd" d="M16.704 4.153a.75.75 0 01.143 1.052l-8 10.5a.75.75 0 01-1.127.075l-4.5-4.5a.75.75 0 011.06-1.06l3.894 3.893 7.48-9.817a.75.75 0 011.05-.143z" clip-rule="evenodd" />
        </svg>
      </div>
      <p class="text-neutral-700 font-medium">
        {{ $t('auth.register.success') }}
      </p>
      <p
        class="text-sm text-neutral-600 max-w-xs mx-auto"
        data-testid="verify-email-notice"
      >
        {{ $t('auth.register.verifyEmailNotice', { email: email }) }}
      </p>
      <router-link
        to="/login"
        class="inline-block text-sm text-brand-600 font-medium hover:text-brand-800"
        data-testid="go-to-login"
      >
        {{ $t('common.goToLogin') }}
      </router-link>
    </div>

    <AppAlert
      v-if="errorText"
      type="error"
      class="mb-4"
    >
      {{ errorText }}
      <!-- When the server emitted validation details (which
           field failed), show them under the generic catalog message. The
           key is absent in Production_Mode deployments — optional field. -->
      <p
        v-if="error && typeof error === 'object' && error.details"
        class="mt-1.5 text-xs opacity-80 break-words"
        data-testid="register-error-details"
      >
        {{ error.details }}
      </p>
    </AppAlert>

    <form
      v-if="!success"
      class="space-y-4"
      @submit.prevent="handleRegister"
    >
      <AppInput
        v-model="email"
        :label="$t('common.email')"
        type="email"
        required
        autocomplete="email"
        placeholder="you@example.com"
      />
      <AppInput
        v-model="username"
        :label="$t('common.username')"
        :hint="$t('auth.register.usernameHint')"
        autocomplete="username"
        placeholder="mia"
      />
      <div>
        <AppInput
          v-model="password"
          :label="$t('common.password')"
          type="password"
          required
          autocomplete="new-password"
          placeholder="••••••••"
        />
        <!-- Strength meter: 4 hairline segments (mockup .pw-meter) -->
        <div
          v-if="password"
          class="flex gap-1.5 mt-2"
          aria-hidden="true"
        >
          <span
            v-for="i in 4"
            :key="i"
            class="h-[3px] flex-1 rounded-full transition-colors duration-150"
            :class="i <= strength
              ? (strength <= 1 ? 'bg-error-500' : strength <= 2 ? 'bg-warning-500' : 'bg-success-500')
              : 'bg-neutral-200'"
          />
        </div>
        <p class="text-xs text-neutral-500 mt-1.5">
          {{ $t('auth.register.passwordHint') }}
        </p>
      </div>
      <AppInput
        v-model="confirmPassword"
        :label="$t('common.confirmPassword')"
        type="password"
        required
        autocomplete="new-password"
        placeholder="••••••••"
      />
      <!-- No `required` attr on purpose: the browser's native constraint
           validation would block the submit event before handleRegister
           runs, and the form must answer with the same catalog/i18n error
           the gated backend produces (see handleRegister's invite check). -->
      <AppInput
        v-if="inviteOnly"
        v-model="inviteCode"
        :label="$t('auth.register.inviteCode')"
        :hint="$t('auth.register.inviteCodeHint')"
        :data-testid="'invite-code'"
        placeholder="········"
      />
      <AppButton
        type="submit"
        :loading="loading"
        block
      >
        {{ loading ? $t('auth.register.creating') : $t('auth.register.submit') }}
      </AppButton>
    </form>

    <p class="mt-6 text-center text-sm text-neutral-500">
      {{ $t('auth.register.haveAccount') }}
      <router-link
        to="/login"
        class="text-brand-600 font-medium hover:text-brand-800"
      >
        {{ $t('auth.register.signIn') }}
      </router-link>
    </p>
  </div>
</template>
